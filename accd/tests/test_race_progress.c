/* The live race order follows completed sectors, not the previous lap order. */
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "handlers.h"
#include "handshake.h"
#include "io.h"
#include "prim.h"
#include "session.h"
#include "state.h"

#include "board.h"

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

static struct Server *
setup(void)
{
	struct Server *s = calloc(1, sizeof(*s));
	int i;
	if (s == NULL)
		exit(2);
	server_init(s);
	s->max_connections = 4;
	s->session_count = 1;
	s->sessions[0].session_type = 10;
	s->sessions[0].duration_min = 30;
	s->session.phase = PHASE_SESSION;
	s->session.green_fired = 1;
	for (i = 0; i < 2; i++) {
		struct CarEntry *car = &s->cars[i];
		car->used = 1;
		car->driver_count = 1;
		car->car_id = (uint16_t)(ACC_CAR_ID_BASE + i);
		car->race.lap_count = 3;
		car->race.grid_position = (int16_t)i;
		car->race.last_split_ms = 300000 + i * 1000;
		car->race.best_lap_ms = 100000 + i * 1000;
		car->race.formation_lap_done = 1;
		car->race.last_split_id = 1;
	}
	session_recompute_standings(s);
	return s;
}

static void
split(struct Server *s, int car, uint8_t sector, int32_t clock)
{
	struct Conn c;
	struct ByteBuf b;
	memset(&c, 0, sizeof(c));
	c.car_id = car;
	c.conn_id = (uint16_t)car;
	c.state = CONN_AUTH;
	c.clock_base_ms = (int64_t)session_green_ms(s);
	bb_init(&b);
	wr_u8(&b, 0x20);
	wr_i32(&b, 30000);
	wr_u8(&b, sector);
	wr_i32(&b, clock);
	wr_u16(&b, 0);
	h_sector_split_bulk(s, &c, b.data, b.wpos);
	bb_free(&b);
}

static void
check_live_order(void)
{
	struct Server *s = setup();
	struct ByteBuf board;
	uint16_t first;

	split(s, 0, 0, 330000);
	split(s, 1, 1, 360000);
	/* No explicit recompute here: the real sector handler must update it. */
	expect(s->cars[1].race.position == 1 && s->cars[0].race.position == 2,
	    "car past sector 2 did not pass car still in sector 2");
	bb_init(&board);
	expect(write_leaderboard_section(&board, s) == 0 && board.wpos > 21,
	    "could not serialize live order");
	if (board.wpos > 21) {
		/* Fixed leaderboard header before the first car record: 20 bytes. */
		first = (uint16_t)(board.data[20] | (board.data[21] << 8));
		expect(first == ACC_CAR_ID_BASE + 1,
		    "client leaderboard still emits the previous leader first");
	}
	bb_free(&board);

	/* Earlier sector arrival wins even when the prior S/F order differs. */
	split(s, 0, 1, 361000);
	expect(s->cars[1].race.position == 1,
	    "same-sector order fell back to the previous lap's crossing");
	/* A delayed message with an earlier crossing time then leads B. */
	split(s, 0, 1, 359000);
	expect(s->cars[0].race.position == 1,
	    "same-sector order did not use the split crossing time");
	/* The split at the line comes just before the lap it ends. */
	split(s, 1, 2, 399990);
	expect(s->cars[1].race.position == 1 &&
	    s->cars[1].race.last_split_id == 3,
	    "car at the line behind a car in the last sector");
	/* A car that starts its lap again keeps the sectors it had. */
	split(s, 1, 0, 399995);
	expect(s->cars[1].race.position == 1 &&
	    s->cars[1].race.last_split_id == 3 &&
	    s->cars[1].race.last_split_ms == 399995,
	    "repeated sector not updated in place");
	split(s, 0, 7, 399996);
	expect(s->cars[0].race.last_split_id == 2 &&
	    s->cars[0].race.last_split_ms == 359000,
	    "sector that does not exist recorded");
	{
		struct Conn c;
		struct ByteBuf lap;
		memset(&c, 0, sizeof(c));
		c.car_id = 1;
		c.conn_id = 1;
		c.state = CONN_AUTH;
		c.clock_base_ms = (int64_t)session_green_ms(s);
		bb_init(&lap);
		wr_u8(&lap, 0x21);
		wr_i32(&lap, 99000);
		wr_i32(&lap, 400000);
		wr_u8(&lap, 0);
		wr_u16(&lap, 0);
		wr_u8(&lap, 0);
		h_sector_split_single(s, &c, lap.data, lap.wpos);
		bb_free(&lap);
	}
	expect(s->cars[1].race.lap_count == 4 &&
	    s->cars[1].race.last_split_id == 0,
	    "finish-line crossing did not reset sector progress");
	expect(s->cars[1].race.position == 1, "sector progress overrode a completed lap");
	server_free(s);
	free(s);
}

static void
check_boundaries(void)
{
	struct Server *s = setup();
	int i;
	for (i = 0; i < 2; i++) {
		s->cars[i].race.lap_count = 0;
		s->cars[i].race.last_split_ms = 0;
		s->cars[i].race.last_split_id = SPLIT_ID_NONE;
	}
	session_recompute_standings(s);
	expect(s->cars[0].race.position == 1, "unstarted cars lost their grid order");
	split(s, 1, 0, 30000);
	expect(s->cars[1].race.position == 1, "first racing lap cannot change order");
	s->session.green_fired = 0;
	session_recompute_standings(s);
	expect(s->cars[0].race.position == 1, "formation reordered the starting grid");
	s->session.green_fired = 1;
	s->cars[1].race.disqualified = 1;
	session_recompute_standings(s);
	expect(s->cars[0].race.position == 1, "sector progress overrode disqualification");
	s->cars[1].race.disqualified = 0;
	s->cars[1].race.car_field = 0x40;
	session_recompute_standings(s);
	expect(s->cars[0].race.position == 1, "sector progress overrode retirement");
	s->cars[1].race.car_field = 0;
	s->sessions[0].session_type = 4;
	session_recompute_standings(s);
	expect(s->cars[0].race.position == 1, "qualifying stopped using best lap");
	server_free(s);
	free(s);
}

/* The first cars can get to a sector or the line before the green flag. */
static void
check_before_green(void)
{
	struct Server *s = setup();
	struct board board;

	split(s, 0, 1, 500);
	split(s, 1, 1, -1000);
	expect(s->cars[1].race.position == 1,
	    "car that was there before the green flag not in front");
	split(s, 0, 1, -2000);
	expect(s->cars[0].race.position == 1,
	    "two cars before the green flag in the wrong order");
	board_get(s, 0, &board);
	expect(board.n == 2 && (int32_t)board.cars[0].time == -2000,
	    "time before the green flag not negative");
	server_free(s);
	free(s);
}

static void
check_finish(void)
{
	struct Server *s = setup();
	struct CarRaceState *a = &s->cars[0].race, *b = &s->cars[1].race;

	/*
	 * The lapped car a took the flag. The car b has done as many laps but
	 * is still on its last one, so it stays in front.
	 */
	s->session.phase = PHASE_OVERTIME;
	a->finished = 1;
	a->last_split_id = 0;
	b->last_split_id = 2;
	b->last_split_ms = 360000;
	session_recompute_standings(s);
	expect(b->position == 1, "lapped car passed a car on the lead lap at the flag");

	/* Two cars on the same lap finish in the order they cross the line. */
	b->finished = 1;
	b->last_split_id = 0;
	b->last_split_ms = 299000;
	session_recompute_standings(s);
	expect(b->position == 1, "finishers not ordered by their crossing");
	split(s, 0, 0, 400000);
	expect(b->position == 1 && a->last_split_id == 0 &&
	    a->last_split_ms == 300000,
	    "split on the cool-down lap changed the order");

	/* A car that did not reach the line keeps the sectors it did. */
	a->finished = b->finished = 0;
	a->last_split_id = 1;
	a->last_split_ms = 390000;
	b->last_split_id = 2;
	b->last_split_ms = 395000;
	s->session.phase = PHASE_ADVANCE;
	s->session.results_written = 1;
	session_recompute_standings(s);
	expect(b->position == 1, "final order ignores the sectors of the last lap");
	server_free(s);
	free(s);
}

/* The time and id of the last split in the results of a finished race. */
static void
check_results_record(void)
{
	struct Server *s = setup();
	struct board board;

	s->cars[0].race.last_split_id = 2;
	s->cars[0].race.last_split_ms = 360000;
	s->cars[1].race.last_split_id = SPLIT_ID_NONE;
	s->cars[1].race.last_split_ms = 0;
	s->cars[1].race.lap_count = 0;
	session_recompute_standings(s);
	board_get(s, 1, &board);
	expect(board.n == 2 && board.cars[0].time == 360000 &&
	    board.cars[0].split == 2,
	    "last split missing from the results");
	expect(board.n == 2 && board.cars[1].time == INT32_MAX &&
	    board.cars[1].split == 0xff,
	    "wrong values for a car without a split");
	server_free(s);
	free(s);
}

int
main(void)
{
	check_live_order();
	check_boundaries();
	check_before_green();
	check_finish();
	check_results_record();
	if (failed)
		return 1;
	puts("PASS: live race order follows sector progress and preserves classification boundaries");
	return 0;
}
