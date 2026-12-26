/*
 * Leaving a session: /next ends it with the post-session wait of a
 * session that ends by itself, a second /next cuts the wait short, and
 * the weekend starting over tells the clients so with two 0x40, before
 * the new session's 0x28.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/socket.h>

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "handlers.h"
#include "io.h"
#include "session.h"
#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static int failed;

static void
expect(int cond, const char *what, const char *stype)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s: %s\n", stype, what);
		failed = 1;
	}
}

int
main(void)
{
	struct sockaddr_in peer;
	struct Server *s;
	struct Conn *c;
	unsigned char buf[65536];
	ssize_t n;
	size_t at, len;
	uint64_t now;
	int sv[2], i, resets = 0, first_state = 0;

	if ((s = calloc(1, sizeof(*s))) == NULL ||
	    socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 ||
	    fcntl(sv[0], F_SETFL, O_NONBLOCK) != 0) {
		perror("setup");
		return 1;
	}
	server_init(s);
	s->max_connections = 4;
	s->session_count = 2;
	s->sessions[0].session_type = 4;
	s->sessions[0].duration_min = 10;
	s->sessions[1].session_type = 10;
	s->sessions[1].duration_min = 15;
	s->post_qualy_s = 10;
	s->post_race_s = 15;

	/* A race in its formation lap. */
	now = mono_ms();
	s->session.session_index = 1;
	s->session.phase = PHASE_FORMATION;
	s->session.ts_valid = 1;
	s->session.ts[0] = now - 1;
	for (i = 1; i < 7; i++)
		s->session.ts[i] = UINT64_MAX;

	session_advance_now(s);
	expect(s->session.ts[6] <= mono_ms(), "/next ends it", "race");
	expect(s->session.advance_at_ms >= now + 15000,
	    "/next waits postRaceSeconds", "race");
	s->session.phase = PHASE_ADVANCE;
	session_advance_now(s);
	expect(s->session.advance_at_ms == 0,
	    "a second /next ends the wait", "race");
	s->session.phase = PHASE_COMPLETED;
	s->session.ts[6] = now + 15000;
	session_advance_now(s);
	expect(s->session.ts[6] <= mono_ms() && s->session.advance_at_ms == 0,
	    "/next ends the wait of a race without overtime", "race");

	/* Nothing to write: only what goes to the clients matters here. */
	s->session.results_written = 1;
	memset(&peer, 0, sizeof(peer));
	if ((c = conn_new(s, sv[0], &peer)) == NULL)
		return 1;
	c->state = CONN_AUTH;
	c->car_id = -1;
	c->is_spectator = 1;
	/* Rules no weather meets are given up, with one 0x40 for the draws. */
	s->weather_rules.active = 1;
	s->weather_rules.temp_min = 90;
	s->weather_rules.temp_max = -1;
	s->weather_rules.temp_max_diff = -1;
	s->weather_rules.rain_min = s->weather_rules.rain_max = -1.0f;
	s->weather_rules.rain_min_diff = s->weather_rules.rain_max_diff = -1.0f;
	s->weather_rules.cloud_min = s->weather_rules.cloud_max = -1.0f;
	s->weather_rules.rain_changes = -1;
	s->weather_rules.abort_after_ms = 20;
	session_advance(s);
	expect(c->state == CONN_AUTH, "the client stays connected", "wrap");
	expect(s->session.session_index == 0, "back to session 0", "wrap");

	n = recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT);
	for (at = 0; n > 0 && at + 3 <= (size_t)n; at += 2 + len) {
		len = (size_t)buf[at] | (size_t)buf[at + 1] << 8;
		if (buf[at + 2] == 0x40) {
			expect(!first_state, "0x40 after the 0x28", "wrap");
			resets++;
		}
		if (buf[at + 2] == 0x28)
			first_state = 1;
	}
	expect(resets == 2, "two weekend resets (0x40)", "wrap");
	expect(first_state, "a session state (0x28)", "wrap");

	conn_drop(s, c);
	server_free(s);
	free(s);
	close(sv[1]);
	if (failed)
		return 1;
	printf("PASS: /next keeps the post-session wait, a wrap says so\n");
	return 0;
}
