/*
 * The welcome message tells a client the rules of the server. Check the
 * ones that come from the configuration.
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

#include "handshake.h"
#include "io.h"
#include "msg.h"
#include "prim.h"
#include "session.h"
#include "state.h"

#include "join.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static int failed;

/* GraphicsRules and the start of RealismRules, equal on every server. */
static const unsigned char anchor[] = {
	0, 5, 0, 5, 0, 4, 0, 0, 0xcd, 0xcc, 0x4c, 0x3f
};
/* Offsets from the anchor. */
#define ASSIST_RULES	(-16)
#define SHORT_FORMATION	28

static struct Server *
new_server(void)
{
	struct Server *s;

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		exit(1);
	}
	server_init(s);
	snprintf(s->track, sizeof(s->track), "monza");
	s->max_connections = 4;
	s->max_car_slots = 4;
	s->session_count = 1;
	s->sessions[0].session_type = 0;
	s->sessions[0].duration_min = 10;
	session_reset(s, 0);
	return s;
}

/* Compare len bytes at an offset from the anchor with what is expected. */
static void
check(struct Server *s, int offset, const unsigned char *want, size_t len,
    const char *what)
{
	unsigned char buf[16384];
	const unsigned char *got = NULL;
	size_t i, n = 0;
	ssize_t r;
	int fd;

	(void)join(s, "S76561199000000001", &fd);
	while (n < sizeof(buf) && (r = read(fd, buf + n, sizeof(buf) - n)) > 0)
		n += (size_t)r;
	for (i = 64; i + 64 < n && got == NULL; i++)
		if (memcmp(buf + i, anchor, sizeof(anchor)) == 0)
			got = buf + i + offset;
	if (got == NULL || memcmp(got, want, len) != 0) {
		fprintf(stderr, "FAIL: %s:", what);
		for (i = 0; got != NULL && i < len; i++)
			fprintf(stderr, " %02x", got[i]);
		fprintf(stderr, "\n");
		failed = 1;
	}
	server_free(s);
	free(s);
	close(fd);
}

int
main(void)
{
	static const unsigned char full[] = { 0 }, brief[] = { 1 };
	/*
	 * Auto gear, auto clutch, stability control minimum and maximum,
	 * engine start, pit limiter, wiper, lights, ideal line, autosteer.
	 */
	static const unsigned char allowed[] = {
		2, 2, 0, 0, 0, 0, 0, 0, 0x80, 0x3f, 2, 2, 2, 2, 2, 2
	};
	static const unsigned char league[] = {
		2, 2, 0, 0, 0, 0, 0, 0, 0x80, 0x3e, 2, 2, 2, 2, 2, 0
	};
	static const unsigned char none[] = {
		0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 2, 0, 0
	};
	struct Server *s;

	check(new_server(), ASSIST_RULES, allowed, sizeof(allowed),
	    "every aid allowed");
	s = new_server();
	s->assist.stability_control_max = 25;
	s->assist.disable_autosteer = 1;
	check(s, ASSIST_RULES, league, sizeof(league),
	    "25% stability control, no autosteer");
	s = new_server();
	s->assist.stability_control_max = 0;
	s->assist.disable_autosteer = 1;
	s->assist.disable_auto_pit_limiter = 1;
	s->assist.disable_auto_gear = 1;
	s->assist.disable_ideal_line = 1;
	check(s, ASSIST_RULES, none, sizeof(none), "no aid allowed");

	check(new_server(), SHORT_FORMATION, brief, 1, "short formation lap");
	s = new_server();
	s->short_formation_lap = 0;
	check(s, SHORT_FORMATION, full, 1, "full formation lap");

	if (failed)
		return 1;
	printf("PASS: clients are told the configured rules\n");
	return 0;
}
