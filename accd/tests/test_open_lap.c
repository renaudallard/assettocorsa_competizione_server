/*
 * A lap counts when its sector 1 was reported, whatever the client's
 * lap flags say: a car that starts from the pits has the out-lap flag
 * on its first real lap. A crossing without a sector 1 before it is
 * relayed to the other drivers and the lobby and changes nothing else.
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
#include "penalty.h"
#include "prim.h"
#include "session.h"
#include "state.h"

#include "race.h"

static int failed;

static void
expect(int cond, const char *what, const char *stype)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s: %s\n", stype, what);
		failed = 1;
	}
}

/* The first laps of a car that left the pits after the green flag. */
static void
check_pit_start(uint8_t type, const char *stype)
{
	struct Server *s;
	struct Conn *c[2];
	struct CarRaceState *r;
	int fd[2];

	s = setup(type, 2, c, fd);
	r = &s->cars[1].race;
	split(s, c[1], 0, 40000);
	split(s, c[1], 1, 80000);
	(void)cross(s, c[1], 259907, 142945, OUTLAP | INLAP, fd[0]);
	expect(r->lap_count == 1, "first lap from the pits not counted", stype);
	expect(r->last_lap_ms == 259907 &&
	    r->completed_lap_flags == (OUTLAP | INLAP),
	    "first lap from the pits not shown as the last lap", stype);
	expect(r->race_time_ms == 142945, "wrong crossing time", stype);
	expect(r->best_lap_ms == 0, "out-lap became the best lap", stype);
	expect(s->results_lap_count == 1, "first lap missing from results", stype);

	split(s, c[1], 0, 180000);
	split(s, c[1], 1, 220000);
	(void)cross(s, c[1], 120000, 262945, CUT | OUTLAP, fd[0]);
	expect(r->lap_count == 2, "second lap not counted", stype);
	expect(s->results_lap_count == 2, "second lap missing from results", stype);
	if (type == 10)
		expect(s->cars[1].race.position == 1,
		    "car two laps up not in front", stype);
	teardown(s, 2, fd);
}

/* Was the lobby told about a lap since the last call? */
static int
lobby_got_lap(int fd)
{
	unsigned char buf[512];

	return read(fd, buf, sizeof(buf)) > 4 && buf[3] == 0xd0;
}

/* Crossings that end no open lap. */
static void
check_no_open_lap(void)
{
	struct Server *s;
	struct Conn *c[2];
	struct CarRaceState *r;
	int fd[2], lobby[2];

	s = setup(10, 2, c, fd);
	r = &s->cars[1].race;
	if (pipe(lobby) == -1 || fcntl(lobby[0], F_SETFL, O_NONBLOCK) == -1) {
		perror("pipe");
		exit(1);
	}
	s->lobby.state = LOBBY_REGISTERED;
	s->lobby.fd = lobby[1];
	expect(cross(s, c[1], 120000, 1000, 0, fd[0]),
	    "crossing not relayed", "race");
	expect(r->lap_count == 0 && r->last_lap_ms == 0 &&
	    r->race_time_ms == 0 && s->results_lap_count == 0,
	    "crossing without sector 1 counted as a lap", "race");

	split(s, c[1], 1, 80000);
	expect(r->last_split_id == SPLIT_ID_NONE,
	    "sector 2 without sector 1 moved the car forward", "race");
	(void)cross(s, c[1], 120000, 120000, 0, fd[0]);
	expect(r->lap_count == 0, "sector 2 opened a lap", "race");
	expect(s->cars[0].race.position == 1, "grid order lost", "race");

	expect(penalty_enqueue(s, 1, EXE_DT, 0, 3, 0, 0, 0) >= 0 &&
	    r->pen.count == 1, "no drive-through queued", "race");
	(void)cross(s, c[1], 120000, 240000, 0, fd[0]);
	expect(r->pen.slots[0].laps_remaining == 3,
	    "crossing without a lap used up a lap to serve", "race");
	split(s, c[1], 0, 280000);
	(void)cross(s, c[1], 120000, 360000, 0, fd[0]);
	expect(r->lap_count == 1 && r->pen.slots[0].laps_remaining == 2,
	    "real lap not counted", "race");
	(void)cross(s, c[1], 120000, 361000, 0, fd[0]);
	expect(r->lap_count == 1, "one lap counted twice", "race");

	/* A lap under way when the session changes ends with it. */
	split(s, c[1], 0, 400000);
	session_reset(s, 1);
	(void)lobby_got_lap(lobby[0]);
	(void)cross(s, c[1], 120000, 440000, 0, fd[0]);
	expect(r->lap_count == 0, "lap carried over to the next session", "race");
	expect(lobby_got_lap(lobby[0]), "lobby not told about the lap", "race");
	(void)cross(s, c[1], 120000, 560000, CUT, fd[0]);
	expect(!lobby_got_lap(lobby[0]), "lobby told about a cut lap", "race");
	teardown(s, 2, fd);
	close(lobby[0]);
}

int
main(void)
{
	check_pit_start(10, "race");
	check_pit_start(4, "qualifying");
	check_pit_start(0, "practice");
	check_no_open_lap();
	if (failed)
		return 1;
	printf("PASS: a lap counts when its sector 1 was reported\n");
	return 0;
}
