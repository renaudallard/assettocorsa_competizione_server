/*
 * What a driver's game reports with a time of its own clock (a lap, a
 * split, a cut, a contact, a stint) reaches the others with that moment
 * on theirs, as the exe sends it (captures of 2026-12-22: within 0.1 s
 * of the receiver's clock).  Off by minutes, the game does not show it.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/socket.h>

#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "handlers.h"
#include "io.h"
#include "msg.h"
#include "prim.h"
#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

/* How far each game's clock is behind the server's, and one way there. */
#define SENDER_BEHIND	10000
#define PEER_BEHIND	3000
#define SENDER_LATENCY	20
#define PEER_LATENCY	40

static int failed;

static void
expect(const char *what, long got, long want, long slack)
{
	if (got < want - slack || got > want + slack) {
		fprintf(stderr, "FAIL %s: %ld, want %ld (+-%ld)\n", what, got,
		    want, slack);
		failed = 1;
	}
}

static struct Conn *
driver(struct Server *s, int car, long behind, long latency, uint64_t now,
    int *fd)
{
	struct sockaddr_in peer;
	struct Conn *c;
	int sv[2];

	memset(&peer, 0, sizeof(peer));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1 ||
	    fcntl(sv[1], F_SETFL, O_NONBLOCK) == -1) {
		perror("socketpair");
		exit(1);
	}
	if ((c = conn_new(s, sv[0], &peer)) == NULL) {
		fprintf(stderr, "conn_new failed\n");
		exit(1);
	}
	c->state = CONN_AUTH;
	c->car_id = car;
	s->cars[car].used = 1;
	s->cars[car].driver_count = 1;
	s->cars[car].race.formation_lap_done = 1;
	c->best_rtt_ms = c->avg_rtt_ms = (uint32_t)(2 * latency);
	c->clock_base_ms = behind;
	c->last_udp_client_ts = (uint32_t)(now - (uint64_t)latency -
	    (uint64_t)behind);
	c->last_udp_server_ms = (uint32_t)now;
	relay_clock_note(c, c->last_udp_client_ts, now);
	*fd = sv[1];
	return c;
}

/* The first message `id` waiting for a driver, or its absence: 0. */
static size_t
received(int fd, uint8_t id, unsigned char *msg, size_t size)
{
	static unsigned char buf[65536];
	ssize_t n = read(fd, buf, sizeof(buf));
	size_t at = 0;

	while (n > 0 && at + 2 < (size_t)n) {
		size_t len = (size_t)buf[at] | (size_t)buf[at + 1] << 8;

		if (at + 2 + len > (size_t)n)
			break;
		if (buf[at + 2] == id && len <= size) {
			memcpy(msg, buf + at + 2, len);
			return len;
		}
		at += 2 + len;
	}
	return 0;
}

static long
i32_at(const unsigned char *p)
{
	return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 |
	    (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

int
main(void)
{
	struct Server *s = calloc(1, sizeof(*s));
	struct Conn *a;
	struct ByteBuf bb;
	unsigned char m[256];
	uint64_t now = mono_ms();
	int fd_a, fd_b;
	int32_t sent = (int32_t)(now - 200 - SENDER_BEHIND);
	int32_t want = (int32_t)(now - 200 - PEER_BEHIND);
	double when = (double)sent, got;

	if (s == NULL)
		return 1;
	server_init(s);
	s->max_connections = 8;
	/* The phase began some time ago: it is no part of a game's clock. */
	s->session.phase_started_ms = now > 90000 ? now - 90000 : 0;
	a = driver(s, 0, SENDER_BEHIND, SENDER_LATENCY, now, &fd_a);
	(void)driver(s, 1, PEER_BEHIND, PEER_LATENCY, now, &fd_b);

	/* A lap: its time and flags as they came, the moment on b's clock. */
	bb_init(&bb);
	(void)wr_u8(&bb, ACP_SECTOR_SPLIT_SINGLE);
	(void)wr_i32(&bb, 108177);
	(void)wr_i32(&bb, sent);
	(void)wr_u8(&bb, 24);
	(void)wr_u16(&bb, 0);
	(void)wr_u8(&bb, 0);
	(void)h_sector_split_single(s, a, bb.data, bb.wpos);
	bb_free(&bb);
	expect("lap relayed", (long)received(fd_b, SRV_SECTOR_SPLIT_RELAY, m,
	    sizeof(m)), 14, 0);
	expect("lap time", i32_at(m + 3), 108177, 0);
	expect("lap's third byte", m[7], 24, 0);
	expect("lap's moment", i32_at(m + 8), want, 2);
	expect("lap not sent back", (long)received(fd_a,
	    SRV_SECTOR_SPLIT_RELAY, m, sizeof(m)), 0, 0);

	/* A split. */
	bb_init(&bb);
	(void)wr_u8(&bb, ACP_SECTOR_SPLIT_BULK);
	(void)wr_i32(&bb, 35286);
	(void)wr_u8(&bb, 0);
	(void)wr_i32(&bb, sent);
	(void)wr_u16(&bb, 0);
	(void)h_sector_split_bulk(s, a, bb.data, bb.wpos);
	bb_free(&bb);
	expect("split relayed", (long)received(fd_b, SRV_SECTOR_SPLITS_RELAY,
	    m, sizeof(m)), 14, 0);
	expect("split's moment", i32_at(m + 8), want, 2);

	/* A cut. */
	bb_init(&bb);
	(void)wr_u8(&bb, ACP_OUT_OF_TRACK);
	(void)wr_u8(&bb, 0);
	(void)wr_i32(&bb, sent);
	(void)h_out_of_track(s, a, bb.data, bb.wpos);
	bb_free(&bb);
	expect("cut relayed", (long)received(fd_b, SRV_OUT_OF_TRACK_RELAY, m,
	    sizeof(m)), 9, 0);
	expect("cut's moment", i32_at(m + 5), want, 2);

	/* A contact goes to everyone, the reporter too, on their own clock. */
	bb_init(&bb);
	(void)wr_u8(&bb, ACP_LAP_COMPLETED);
	(void)wr_u16(&bb, s->cars[0].car_id);
	(void)wr_u16(&bb, s->cars[1].car_id);
	(void)wr_i32(&bb, sent);
	(void)wr_u8(&bb, 0xff);
	(void)h_lap_completed(s, a, bb.data, bb.wpos);
	bb_free(&bb);
	expect("contact relayed", (long)received(fd_b, SRV_LAP_BROADCAST, m,
	    sizeof(m)), 10, 0);
	expect("contact's moment", i32_at(m + 5), want, 2);
	expect("contact sent back", (long)received(fd_a, SRV_LAP_BROADCAST, m,
	    sizeof(m)), 10, 0);
	expect("contact's moment for its reporter", i32_at(m + 5), sent, 0);

	/* A stint's start, as a double. */
	bb_init(&bb);
	(void)wr_u8(&bb, ACP_DRIVER_STINT_RESET);
	(void)wr_u8(&bb, 1);
	{
		uint64_t bits;

		memcpy(&bits, &when, sizeof(bits));
		(void)wr_u64(&bb, bits);
	}
	(void)h_driver_stint_reset(s, a, bb.data, bb.wpos);
	bb_free(&bb);
	expect("stint relayed", (long)received(fd_b, SRV_DRIVER_STINT_RELAY,
	    m, sizeof(m)), 12, 0);
	memcpy(&got, m + 4, sizeof(got));
	expect("stint's moment", (long)got, want, 2);

	server_free(s);
	free(s);
	close(fd_a);
	close(fd_b);
	if (failed)
		return 1;
	printf("PASS: laps, splits, cuts, contacts and stints reach the "
	    "others on their own clock\n");
	return 0;
}
