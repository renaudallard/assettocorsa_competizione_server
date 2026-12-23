/*
 * A drive-through or stop and go that is still open when a car takes the
 * flag becomes a time penalty on that crossing. It does not use up a
 * last lap and is not left to the end of the session.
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
#include "handshake.h"
#include "io.h"
#include "penalty.h"
#include "prim.h"
#include "session.h"
#include "state.h"

#include "board.h"
#include "race.h"

static int failed;

static void
expect(int cond, const char *what, const char *name)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s: %s\n", name, what);
		failed = 1;
	}
}

/* A race of two cars, one lap each, whose clock ran out. */
static struct Server *
last_lap(struct Conn **c, int *fd)
{
	struct Server *s = setup(10, 2, c, fd);
	uint64_t now = mono_ms();
	int i;

	for (i = 0; i < 2; i++) {
		split(s, c[i], 0, 40000 + i);
		(void)cross(s, c[i], 120000, 120000 + i, 0, fd[1 - i]);
		split(s, c[i], 0, 160000 + i);
	}
	s->session.phase = PHASE_OVERTIME;
	s->session.ts[4] = now - 1;
	s->session.ts[5] = now + 120000;
	s->session.ts[6] = now + 135000;
	s->session.overtime_hold = 1;
	s->session.cars_in_overtime = 2;
	s->session.overtime_leader_armed = 1;
	return s;
}

/* What the leaderboard shows for the first car. */
static int
shown(struct Server *s, uint8_t penalty, uint8_t value)
{
	struct board board;
	int i;

	board_get(s, 0, &board);
	for (i = 0; i < board.n; i++)
		if (board.cars[i].car_id == ACC_CAR_ID_BASE)
			return board.cars[i].penalty == penalty &&
			    board.cars[i].value == value;
	return 0;
}

/* Take the flag with one penalty open and before seconds of time. */
static void
check_convert(const char *name, uint8_t kind, int32_t laps, int32_t before,
    uint32_t secs)
{
	struct Server *s;
	struct Conn *c[2];
	int fd[2];

	s = last_lap(c, fd);
	if (before > 0)
		report(s, c[0], 0, EXE_TP, before);
	report(s, c[0], 0, kind, laps);
	(void)cross(s, c[0], 120000, 240000, 0, fd[1]);
	expect(s->cars[0].race.finished, "car not finished", name);
	expect(!s->cars[0].race.disqualified,
	    "disqualified for the last lap", name);
	expect(penalty_total_ms(&s->cars[0].race.pen) == secs * 1000,
	    "wrong time penalty", name);
	expect(shown(s, 14, (uint8_t)secs), "time penalty not shown", name);
	teardown(s, 2, fd);
}

/* The time depends on the track, not on the timeMultiplier of the race. */
static void
check_track(const char *track, uint32_t dt, uint32_t sg10, uint32_t sg20,
    uint32_t sg30)
{
	uint32_t want[4];
	struct Server *s;
	struct Conn *c[2];
	int fd[2], i;

	want[0] = dt;
	want[1] = sg10;
	want[2] = sg20;
	want[3] = sg30;
	for (i = 0; i < 4; i++) {
		s = last_lap(c, fd);
		(void)snprintf(s->track, sizeof(s->track), "%s", track);
		s->sessions[0].time_multiplier = 3;
		report(s, c[0], 0, (uint8_t)(EXE_DT + i), 3);
		(void)cross(s, c[0], 120000, 240000, 0, fd[1]);
		expect(penalty_total_ms(&s->cars[0].race.pen) ==
		    want[i] * 1000, "wrong time penalty", track);
		teardown(s, 2, fd);
	}
}

/* The total that reaches 256 s disqualifies the car. */
static void
check_limit(void)
{
	struct Server *s;
	struct Conn *c[2];
	int fd[2];

	s = last_lap(c, fd);
	report(s, c[0], 0, EXE_TP, 200);
	report(s, c[0], 0, EXE_SG30, 3);
	(void)cross(s, c[0], 120000, 240000, 0, fd[1]);
	expect(s->cars[0].race.disqualified && shown(s, 19, 0),
	    "not disqualified", "256 s");
	teardown(s, 2, fd);
}

/* A driver cannot serve the penalty after the flag. */
static void
check_after_flag(void)
{
	struct Server *s;
	struct Conn *c[2];
	struct ByteBuf b;
	int fd[2];

	s = last_lap(c, fd);
	report(s, c[0], 0, EXE_DT, 3);
	(void)cross(s, c[0], 120000, 240000, 0, fd[1]);
	bb_init(&b);
	(void)wr_u8(&b, 0x42);
	(void)wr_u64(&b, 0);
	(void)h_lap_tick(s, c[0], b.data, b.wpos);
	bb_free(&b);
	expect(penalty_total_ms(&s->cars[0].race.pen) == 30000,
	    "served on the cool-down lap", "after the flag");
	teardown(s, 2, fd);
}

/* A car a lap down does not finish before the leader. */
static void
check_lapped(void)
{
	struct Server *s;
	struct Conn *c[2];
	int fd[2];

	s = last_lap(c, fd);
	s->cars[1].race.lap_count = 5;
	session_recompute_standings(s);
	report(s, c[0], 0, EXE_DT, 3);
	(void)cross(s, c[0], 120000, 240000, 0, fd[1]);
	expect(!s->cars[0].race.finished &&
	    s->cars[0].race.pen.slots[0].laps_remaining == 2 &&
	    penalty_total_ms(&s->cars[0].race.pen) == 0,
	    "penalty converted before the flag", "lapped car");

	/* The race ends with the car still out on its last lap. */
	s->session.phase = PHASE_COMPLETED;
	stint_check_violations(s);
	expect(penalty_total_ms(&s->cars[0].race.pen) == 0,
	    "time penalty for a car that did not finish", "lapped car");
	teardown(s, 2, fd);
}

/*
 * A missed mandatory pit stop is the only penalty of the finish, the open
 * one goes on.
 */
static void
check_mandatory_pit(void)
{
	struct Server *s;
	struct Conn *c[2];
	int fd[2];

	s = last_lap(c, fd);
	s->mandatory_pit_count = 1;
	report(s, c[0], 0, EXE_DT, 3);
	(void)cross(s, c[0], 120000, 240000, 0, fd[1]);
	expect(penalty_total_ms(&s->cars[0].race.pen) == 130000 &&
	    s->cars[0].race.pen.slots[0].laps_remaining == 2,
	    "wrong penalties", "mandatory pit");
	teardown(s, 2, fd);
}

int
main(void)
{
	check_convert("drive-through", EXE_DT, 3, 0, 30);
	check_convert("drive-through, last lap", EXE_DT, 1, 0, 30);
	check_convert("stop and go 10", EXE_SG10, 2, 0, 40);
	check_convert("stop and go 20", EXE_SG20, 1, 0, 50);
	check_convert("stop and go 30", EXE_SG30, 3, 0, 60);
	check_convert("15 s and drive-through", EXE_DT, 3, 15, 45);
	check_track("monza", 30, 40, 50, 60);
	check_track("indianapolis", 60, 80, 100, 120);
	check_track("spa", 80, 106, 133, 160);
	check_limit();
	check_after_flag();
	check_lapped();
	check_mandatory_pit();
	if (failed)
		return 1;
	printf("PASS: a pending penalty becomes time at the flag\n");
	return 0;
}
