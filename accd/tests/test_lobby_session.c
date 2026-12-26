/*
 * What the public lobby is told about the running session, as a stock
 * server sends it: the session's index in the weekend's list (not its
 * type), and the race's own phase from the green flag on.  A
 * registration during the race names the race too.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/socket.h>

#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "io.h"
#include "lobby.h"
#include "session.h"
#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static int failed;

static void
expect(int cond, const char *what)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", what);
		failed = 1;
	}
}

/* The next 0xcb frame's session index, phase and seconds left. */
static int
next_update(int fd, int *index, int *phase, int *left)
{
	unsigned char h[2], b[4096];
	size_t n;

	while (recv(fd, h, 2, MSG_DONTWAIT) == 2) {
		n = (size_t)(h[0] | h[1] << 8);
		if (n > sizeof(b) || recv(fd, b, n, MSG_DONTWAIT) != (ssize_t)n)
			return -1;
		if (n != 16 || b[1] != 0xcb)
			continue;
		*index = b[11];
		*phase = b[12];
		*left = b[13] | b[14] << 8;
		return 0;
	}
	return -1;
}

static void
expect_update(int fd, int index, int phase, int left, const char *what)
{
	int i = -1, p = -1, t = -1;

	if (next_update(fd, &i, &p, &t) < 0 || i != index || p != phase ||
	    t < left - 1 || t > left) {
		fprintf(stderr, "FAIL: %s: session %d phase %d left %d, "
		    "expected %d %d %d\n", what, i, p, t, index, phase, left);
		failed = 1;
	}
}

int
main(void)
{
	struct Server *s;
	struct LobbyClient *l;
	unsigned char b[4096];
	uint64_t now = mono_ms();
	ssize_t n;
	int sv[2], i, p, t;

	if ((s = calloc(1, sizeof(*s))) == NULL ||
	    socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
		perror("setup");
		return 1;
	}
	server_init(s);
	l = &s->lobby;
	lobby_init(l);
	s->session_count = 2;
	s->sessions[0].session_type = 4;
	s->sessions[0].duration_min = 10;
	s->sessions[1].session_type = 10;
	s->sessions[1].duration_min = 15;
	l->fd = sv[0];
	l->state = LOBBY_REGISTERED;
	l->last_keepalive_ms = now;

	s->session.session_index = 0;
	s->session.phase = PHASE_SESSION;
	s->session.time_remaining_ms = 600000;
	lobby_notify_session_changed(l);
	lobby_tick(l, s);
	expect_update(sv[1], 0, 5, 600, "qualifying");

	s->session.session_index = 1;
	s->session.phase = PHASE_FORMATION;
	s->session.time_remaining_ms = 0;
	lobby_notify_session_changed(l);
	lobby_tick(l, s);
	expect_update(sv[1], 1, 2, 900, "race, before the formation lap");

	/* Lined up for the start, the green flag not in sight. */
	s->session.phase = PHASE_SESSION;
	s->session.ts[3] = UINT64_MAX;
	lobby_notify_session_changed(l);
	lobby_tick(l, s);
	expect_update(sv[1], 1, 4, 900, "race, before green");
	lobby_tick(l, s);
	expect(next_update(sv[1], &i, &p, &t) < 0, "an update without a change");

	/* Green: no phase change in here, one update for the lobby. */
	s->session.green_fired = 1;
	s->session.ts[3] = now;
	s->session.time_remaining_ms = 900000;
	lobby_tick(l, s);
	expect_update(sv[1], 1, 5, 900, "race, green");
	lobby_tick(l, s);
	expect(next_update(sv[1], &i, &p, &t) < 0, "a second update at green");

	s->session.phase = PHASE_OVERTIME;
	lobby_notify_session_changed(l);
	lobby_tick(l, s);
	expect_update(sv[1], 1, 5, 0, "race, overtime");

	/*
	 * The link comes back during the race.  The index stands before
	 * the empty alt-id and the two tokens (66 and 12 bytes).
	 */
	l->state = LOBBY_CONNECTING;
	lobby_handle_io(l, s, POLLOUT);
	expect(l->state == LOBBY_REGISTERING, "not registering");
	n = recv(sv[1], b, sizeof(b), MSG_DONTWAIT);
	expect(n > 256 + 80 && b[n - 80] == 1,
	    "registration during the race does not name the race");

	/* Everyone leaves: no phase change follows until somebody joins. */
	l->state = LOBBY_REGISTERED;
	session_reset(s, 0);
	lobby_tick(l, s);
	expect_update(sv[1], 0, 1, 600, "back to an empty qualifying");

	lobby_shutdown(l);
	close(sv[1]);
	server_free(s);
	free(s);
	if (!failed)
		printf("PASS: the lobby is told the running session\n");
	return failed;
}
