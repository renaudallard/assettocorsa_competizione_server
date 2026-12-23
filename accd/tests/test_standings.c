/*
 * The standings rank a driver who left with the connected ones: a
 * faster departed car stays ahead of a slower connected car instead
 * of keeping a stale position that collides with a live one, and a
 * departed car without a lap this session drops out with no position.
 * The live leaderboard only has the connected cars, the results have the
 * departed ones as well.
 */

#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "handshake.h"
#include "io.h"
#include "prim.h"
#include "session.h"
#include "state.h"

#include "board.h"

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

static struct Server *
new_server(uint8_t type)
{
	struct Server *s;
	int i;

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		exit(1);
	}
	server_init(s);
	s->max_connections = 4;
	s->session_count = 1;
	s->sessions[0].session_type = type;
	s->session.session_index = 0;
	for (i = 0; i < 3; i++)
		s->cars[i].driver_count = 1;
	return s;
}

/* Car 0 is connected, car 1 left after a lap. */
static void
check_boards(struct Server *s, const char *stype)
{
	struct board b;

	board_get(s, 0, &b);
	expect(b.n == 1 && b.cars[0].car_id == s->cars[0].car_id,
	    "departed car in the live leaderboard", stype);
	board_get(s, 1, &b);
	expect(b.n == 2 && b.cars[0].car_id == s->cars[1].car_id &&
	    b.cars[1].car_id == s->cars[0].car_id,
	    "departed car not in the results", stype);
}

static void
check_timed(uint8_t type, const char *stype)
{
	struct Server *s = new_server(type);

	/* Connected car, 100 s best, still holding position 1. */
	s->cars[0].used = 1;
	s->cars[0].race.lap_count = 2;
	s->cars[0].race.best_lap_ms = 100000;
	s->cars[0].race.position = 1;
	/* Departed car, 90 s best, its old position collides. */
	s->cars[1].race.lap_count = 1;
	s->cars[1].race.best_lap_ms = 90000;
	s->cars[1].race.position = 1;
	/* Departed car without a lap this session. */
	s->cars[2].race.position = 2;

	session_recompute_standings(s);
	expect(s->cars[1].race.position == 1,
	    "faster departed car not first", stype);
	expect(s->cars[0].race.position == 2,
	    "slower connected car not second", stype);
	expect(s->cars[2].race.position == 0,
	    "departed car without a lap kept a position", stype);
	check_boards(s, stype);
	server_free(s);
	free(s);
}

static void
check_race(void)
{
	struct Server *s = new_server(10);

	s->cars[0].used = 1;
	s->cars[0].race.lap_count = 5;
	s->cars[0].race.position = 1;
	/* Departed a lap ahead. */
	s->cars[1].race.lap_count = 6;
	s->cars[1].race.position = 1;

	session_recompute_standings(s);
	expect(s->cars[1].race.position == 1 &&
	    s->cars[0].race.position == 2,
	    "departed car a lap ahead not ranked first", "race");
	check_boards(s, "race");
	server_free(s);
	free(s);
}

int
main(void)
{
	check_timed(0, "practice");
	check_timed(4, "qualifying");
	check_race();
	if (failed)
		return 1;
	printf("PASS: departed cars ranked with connected ones\n");
	return 0;
}
