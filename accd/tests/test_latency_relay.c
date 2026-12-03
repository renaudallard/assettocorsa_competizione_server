/*
 * A 0x5e latency report is relayed as chat to the target driver only
 * when both ends are authenticated drivers: never from a shadow-banned
 * driver or a monitor, and never to a connection still in handshake.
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

#include "dispatch.h"
#include "io.h"
#include "prim.h"
#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static int failed;

static struct Conn *
conn(struct Server *s, const struct sockaddr_in *peer, int *peer_fd)
{
	struct Conn *c;
	int sv[2];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1 ||
	    fcntl(sv[1], F_SETFL, O_NONBLOCK) == -1) {
		perror("socketpair");
		exit(1);
	}
	if ((c = conn_new(s, sv[0], peer)) == NULL) {
		fprintf(stderr, "conn_new failed\n");
		exit(1);
	}
	c->state = CONN_AUTH;
	*peer_fd = sv[1];
	return c;
}

/* Send a 0x5e from src about dst and report whether dst got chat. */
static int
relayed(struct Server *s, const struct sockaddr_in *peer,
    const struct Conn *src, const struct Conn *dst, int dst_fd)
{
	struct ByteBuf bb;
	unsigned char buf[512];
	double ms = 123.0;
	uint64_t bits;

	memcpy(&bits, &ms, sizeof(bits));
	bb_init(&bb);
	(void)wr_u8(&bb, 0x5e);
	(void)wr_u16(&bb, src->conn_id);
	(void)wr_u16(&bb, dst->conn_id);
	(void)wr_u64(&bb, bits);
	(void)wr_u8(&bb, 1);
	dispatch_udp(s, peer, bb.data, bb.wpos);
	bb_free(&bb);
	return read(dst_fd, buf, sizeof(buf)) > 0;
}

static void
expect(int cond, const char *what)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", what);
		failed = 1;
	}
}

int
main(void)
{
	struct Server *s;
	struct sockaddr_in peer;
	struct Conn *src, *dst;
	int src_fd, dst_fd;

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		return 1;
	}
	server_init(s);
	s->max_connections = 8;
	memset(&peer, 0, sizeof(peer));
	src = conn(s, &peer, &src_fd);
	dst = conn(s, &peer, &dst_fd);

	expect(relayed(s, &peer, src, dst, dst_fd), "driver report relayed");
	src->hellbanned = 1;
	expect(!relayed(s, &peer, src, dst, dst_fd),
	    "shadow-banned driver report relayed");
	src->hellbanned = 0;
	src->is_smpr = 1;
	expect(!relayed(s, &peer, src, dst, dst_fd), "monitor report relayed");
	src->is_smpr = 0;
	dst->state = CONN_UNAUTH;
	expect(!relayed(s, &peer, src, dst, dst_fd),
	    "report relayed to a connection in handshake");

	server_free(s);
	free(s);
	close(src_fd);
	close(dst_fd);
	if (failed)
		return 1;
	printf("PASS: latency reports reach authenticated drivers only\n");
	return 0;
}
