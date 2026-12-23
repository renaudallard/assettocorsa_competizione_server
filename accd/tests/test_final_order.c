/*
 * The time penalties of a race count in its final standings: the cars
 * are ranked with them as soon as the race is over, in the leaderboard,
 * in the results and in the results file.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/socket.h>

#include <dirent.h>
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
#include "results_file.h"

static int failed;

static void
expect(int cond, const char *what, const char *name)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s: %s\n", name, what);
		failed = 1;
	}
}

/* Whether the leaderboard has the car in this place, with these values. */
static int
line(struct Server *s, int results, int place, int car, uint16_t status,
    uint32_t time)
{
	struct board board;
	const struct board_car *c = &board.cars[place - 1];

	board_get(s, results, &board);
	return board.n >= place && c->car_id == ACC_CAR_ID_BASE + car &&
	    c->status == status && c->time == time;
}

/* The time is up, for the overtime too, which ends one tick earlier. */
static void
end_session(struct Server *s)
{
	uint64_t now = mono_ms();
	int i;

	for (i = 4; i < 7; i++)
		s->session.ts[i] = now - 1;
	session_tick(s);
	session_tick(s);
}

/*
 * Two laps in a race, then the flag: the first car at 240 s and the
 * second one 5 s later. The third is a lap down and the fourth never
 * reached a sector.
 */
static struct Server *
finished(struct Conn **c, int *fd)
{
	struct Server *s = setup(10, 4, c, fd);
	int i;

	for (i = 0; i < 2; i++) {
		split(s, c[i], 0, 40000 + i);
		(void)cross(s, c[i], 120000, 120000 + i, 0, fd[3]);
		split(s, c[i], 0, 160000 + i);
	}
	split(s, c[2], 0, 45000);
	(void)cross(s, c[2], 130000, 130000, 0, fd[3]);
	return s;
}

static void
flag(struct Server *s, struct Conn **c, int *fd)
{
	s->session.phase = PHASE_OVERTIME;
	s->session.overtime_hold = 1;
	s->session.cars_in_overtime = 3;
	s->session.overtime_leader_armed = 1;
	(void)cross(s, c[0], 120000, 240000, 0, fd[3]);
	(void)cross(s, c[1], 125000, 245000, 0, fd[3]);
}

static void
check_race(void)
{
	static const char name[] = "race";
	struct Server *s;
	struct Conn *c[4];
	int fd[4];

	s = finished(c, fd);
	report(s, c[0], 0, EXE_DT, 3);
	report(s, c[2], 3, EXE_TP, 5);
	flag(s, c, fd);
	/* The winner on the road keeps its place until the race is over. */
	expect(line(s, 0, 1, 0, 0x400, 240000) &&
	    line(s, 0, 2, 1, 0x400, 245000),
	    "penalty counted before the end", name);

	end_session(s);
	expect(s->session.phase == PHASE_ADVANCE, "race not over", name);
	expect(line(s, 0, 1, 1, 0x400, 245000) &&
	    line(s, 0, 2, 0, 0x2400, 270000),
	    "penalty not in the final leaderboard", name);
	expect(line(s, 1, 1, 1, 0x400, 245000) &&
	    line(s, 1, 2, 0, 0x2400, 270000),
	    "penalty not in the results", name);
	/* Laps count first, and a car without a time gets no penalty. */
	expect(line(s, 0, 3, 2, 0x2000, 135000) &&
	    line(s, 0, 4, 3, 0, INT32_MAX), "wrong places at the back", name);

	/* Race control can still change it. */
	penalty_clear_tp(s, 0);
	expect(line(s, 0, 1, 0, 0x400, 240000),
	    "cleared penalty still counted", name);
	(void)penalty_enqueue(s, 0, EXE_TP, 8, 5, 0, 0, REASON_RACE_CONTROL);
	expect(line(s, 0, 1, 0, 0x2400, 245000), "order of a tie changed",
	    name);
	(void)penalty_enqueue(s, 0, EXE_TP, 8, 5, 0, 0, REASON_RACE_CONTROL);
	expect(line(s, 0, 1, 1, 0x400, 245000) &&
	    line(s, 0, 2, 0, 0x2400, 250000), "added penalty not counted",
	    name);

	/* The next session starts without them. */
	session_reset(s, 1);
	expect(!s->session.over, "next session starts as over", name);
	teardown(s, 4, fd);
}

/* The checks at the end come before the final order. */
static void
check_disqualified(void)
{
	struct Server *s;
	struct Conn *c[4];
	int fd[4];

	s = finished(c, fd);
	flag(s, c, fd);
	/* The lap that finished the car came too early for the check. */
	s->cars[0].race.race_end_checked = 0;
	s->driver_stint_time_s = 60;
	s->cars[0].race.driver_stint_ms[0] = 61000;
	end_session(s);
	expect(line(s, 0, 1, 1, 0x400, 245000) && s->cars[0].race.position == 4,
	    "disqualified car keeps its place", "stint too long");
	teardown(s, 4, fd);
}

/* In qualifying a time penalty changes neither the order nor a time. */
static void
check_qualifying(void)
{
	struct Server *s;
	struct Conn *c[2];
	int fd[2], i;

	s = setup(4, 2, c, fd);
	for (i = 0; i < 2; i++) {
		split(s, c[i], 0, 40000 + i);
		(void)cross(s, c[i], 120000 + i, 120000 + i, 0, fd[1 - i]);
	}
	(void)penalty_enqueue(s, 0, EXE_TP, 8, 15, 0, 0, REASON_RACE_CONTROL);
	end_session(s);
	expect(line(s, 0, 1, 0, 0, 120000) && line(s, 1, 1, 0, 0, 120000),
	    "time penalty counted", "qualifying");
	teardown(s, 2, fd);
}

/* Everybody leaves before the end, the file still has the penalties. */
static void
check_abandoned(void)
{
	static const char key[] = "\"totalTime\":";
	static const long want[] = { 160001, 175000, 130000 };
	const char *p;
	struct Server *s;
	struct Conn *c[4];
	int fd[4], i;

	results_enter();
	s = finished(c, fd);
	s->dump_leaderboards = 1;
	(void)penalty_enqueue(s, 0, EXE_TP, 8, 15, 0, 0, REASON_RACE_CONTROL);
	for (i = 0; i < 4; i++)
		conn_drop(s, c[i]);
	session_dump_abandoned(s);
	for (i = 0, p = results_text(); i < 3; i++) {
		if ((p = strstr(p, key)) == NULL)
			break;
		p += sizeof(key) - 1;
		expect(strtol(p, NULL, 10) == want[i],
		    "wrong order or total time", "abandoned race");
	}
	expect(i == 3, "cars missing in the file", "abandoned race");
	results_leave();
	teardown(s, 4, fd);
}

int
main(void)
{
	check_race();
	check_disqualified();
	check_qualifying();
	check_abandoned();
	if (failed)
		return 1;
	printf("PASS: time penalties count in the final order of a race\n");
	return 0;
}
