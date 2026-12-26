/* The live race order follows completed sectors, not the previous lap order. */
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
line(struct Server *s, int car, int32_t ms, int32_t clock)
{
	struct Conn c;
	struct ByteBuf b;
	memset(&c, 0, sizeof(c));
	c.car_id = car;
	c.conn_id = (uint16_t)car;
	c.state = CONN_AUTH;
	c.clock_base_ms = (int64_t)session_green_ms(s);
	bb_init(&b);
	wr_u8(&b, 0x21);
	wr_i32(&b, ms);
	wr_i32(&b, clock);
	wr_u8(&b, 0);
	wr_u16(&b, 0);
	wr_u8(&b, 0);
	h_sector_split_single(s, &c, b.data, b.wpos);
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
	line(s, 1, 99000, 400000);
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

/*
 * On a full formation lap the clients report sector 1 and, at the line, a
 * lap of -1 ms. Some tracks have the start after the line, so the race may
 * not have a start time yet. The second car is at the line first, the
 * other one before or after the race got its start time.
 */
static void
check_formation_lap(int after)
{
	struct Server *s = setup();
	uint64_t now = mono_ms();
	struct board board;
	int i;

	for (i = 0; i < 2; i++) {
		s->cars[i].race.lap_count = 0;
		s->cars[i].race.last_split_ms = 0;
		s->cars[i].race.last_split_id = SPLIT_ID_NONE;
	}
	s->session.green_fired = 0;
	s->session.ts_valid = 1;
	s->session.ts[0] = s->session.ts[1] = now - 100000;
	for (i = 2; i < 7; i++)
		s->session.ts[i] = UINT64_MAX;
	s->session.formation_ended = 1;
	s->session.green_trigger = s->green_trigger_start;
	s->session_start_ms = now - 100000;

	split(s, 0, 0, 40000);
	split(s, 1, 0, 41000);
	line(s, 1, -1, 98000);
	if (!after)
		line(s, 0, -1, 99000);
	board_get(s, 0, &board);
	expect(board.n == 2 && board.cars[0].time == INT32_MAX &&
	    board.cars[1].time == INT32_MAX, "times before the race has any");

	(void)session_advance_race_triggers(s, s->green_trigger_start + 0.01f);
	expect(s->session.green_fired, "race not started");
	if (after)
		line(s, 0, -1, -500);
	expect(s->cars[0].race.lap_count == 1 &&
	    s->cars[1].race.lap_count == 1, "formation lap not counted");
	expect(s->cars[1].race.position == 1,
	    "first car at the line not in front");
	board_get(s, 0, &board);
	expect(board.n == 2 && (int32_t)board.cars[0].time < -500 &&
	    (int32_t)board.cars[1].time < 0 &&
	    (int32_t)board.cars[0].time < (int32_t)board.cars[1].time,
	    "wrong times for the crossings before the green flag");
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

/*
 * Two drivers cross 700 ms apart; one joined 40 minutes before the other, so
 * their own clocks are 40 minutes apart.  The console's timestampMS must have
 * them 700 ms apart, for a split and for a lap.
 */
static void
check_console_clock(void)
{
	struct Server *s = setup();
	struct Conn c;
	struct ByteBuf b;
	FILE *f = tmpfile();
	char line[512];
	long long at[4] = { -1, -1, -1, -1 };
	int64_t now = (int64_t)mono_ms();
	int out, i, n = 0;

	if (f == NULL)
		exit(2);
	s->started_ms = (uint64_t)(now - 3600000);
	s->cars[0].race.last_split_id = s->cars[1].race.last_split_id = 0;
	fflush(stdout);
	out = dup(STDOUT_FILENO);
	dup2(fileno(f), STDOUT_FILENO);
	for (i = 0; i < 4; i++) {
		int car = i % 2;
		int32_t clock = car == 0 ? 2700000 : 300700;

		memset(&c, 0, sizeof(c));
		c.car_id = car;
		c.conn_id = (uint16_t)car;
		c.state = CONN_AUTH;
		c.clock_base_ms = now - 10000 - (car == 0 ? 2700000 : 300000);
		bb_init(&b);
		wr_u8(&b, i < 2 ? 0x20 : 0x21);
		wr_i32(&b, 30000);
		if (i < 2)
			wr_u8(&b, 0);
		wr_i32(&b, clock);
		if (i >= 2)
			wr_u8(&b, 0);
		wr_u16(&b, 0);
		if (i >= 2)
			wr_u8(&b, 0);
		if (i < 2)
			h_sector_split_bulk(s, &c, b.data, b.wpos);
		else
			h_sector_split_single(s, &c, b.data, b.wpos);
		bb_free(&b);
	}
	fflush(stdout);
	dup2(out, STDOUT_FILENO);
	close(out);
	rewind(f);
	while (n < 4 && fgets(line, sizeof(line), f) != NULL) {
		char *p = strstr(line, "timestampMS ");

		if (p != NULL)
			at[n++] = atoll(p + strlen("timestampMS "));
	}
	fclose(f);
	expect(n == 4, "a crossing has no console line");
	expect(at[0] == 3590000, "a split is not timed on the server's clock");
	expect(at[1] - at[0] == 700, "splits of two drivers are not on one clock");
	expect(at[2] == 3590000 && at[3] - at[2] == 700,
	    "laps of two drivers are not on one clock");
	server_free(s);
	free(s);
}

/*
 * The console lines of a lap, as in the stock server's log: one for each
 * split, a second space from the second on, none for a sector driven
 * again, then the lap.  The flags of the lap come at the end.  A lap
 * without a time has dashes, and only the splits it made.
 */
static void
check_console_lines(void)
{
	static const char *const want[] = {
		"Lap carId 1001, driverId 0, lapTime 35791:23:647, S1 0:33:575, "
		    "fuel 0.000000, hasCut , OutLap \n",
		"Lap  carId 1001, driverId 0, lapTime 35791:23:647, S1 0:29:735, "
		    "S2 0:03:050, fuel 0.000000, hasCut , OutLap \n",
		"Lap  carId 1001, driverId 0, lapTime 35791:23:647, S1 0:29:735, "
		    "S2 0:03:050, S3 1:09:915, fuel 0.000000, hasCut , OutLap \n",
		"Lap carId 1001, driverId 0, lapTime 1:42:700, S1 0:29:735, "
		    "S2 0:03:050, S3 1:09:915, fuel 0.000000, hasCut , OutLap \n",
		"Lap carId 1001, driverId 0, lapTime 35791:23:647, S1 0:30:000, "
		    "fuel 0.000000, hasCut , OutLap \n",
		"Lap carId 1001, driverId 0, lapTime -:--:---, S1 0:30:000, "
		    "fuel 0.000000, hasCut , OutLap \n",
	};
	/* Sector 3 stands for the line. */
	static const struct { uint8_t sector; int32_t ms; } msg[] = {
		{ 0, 33575 }, { 0, 29735 }, { 1, 3050 }, { 2, 69915 },
		{ 3, 102700 }, { 0, 30000 }, { 3, -1 },
	};
	struct Server *s = setup();
	struct Conn c;
	struct ByteBuf b;
	FILE *f = tmpfile();
	char line[512];
	int out, i, n = 0;

	if (f == NULL)
		exit(2);
	memset(&c, 0, sizeof(c));
	c.state = CONN_AUTH;
	s->cars[0].race.last_split_id = 0;
	fflush(stdout);
	out = dup(STDOUT_FILENO);
	dup2(fileno(f), STDOUT_FILENO);
	for (i = 0; i < 7; i++) {
		int line = msg[i].sector == 3;

		bb_init(&b);
		wr_u8(&b, line ? 0x21 : 0x20);
		wr_i32(&b, msg[i].ms);
		if (!line)
			wr_u8(&b, msg[i].sector);
		wr_i32(&b, 0);
		if (line)
			wr_u8(&b, 0);
		wr_u16(&b, 0x0005);
		if (line)
			wr_u8(&b, 0);
		if (!line)
			h_sector_split_bulk(s, &c, b.data, b.wpos);
		else
			h_sector_split_single(s, &c, b.data, b.wpos);
		bb_free(&b);
	}
	fflush(stdout);
	dup2(out, STDOUT_FILENO);
	close(out);
	rewind(f);
	while (fgets(line, sizeof(line), f) != NULL) {
		char *from = strstr(line, ", timestampMS "), *to;

		if (strncmp(line, "Lap ", 4) != 0)
			continue;
		/* The clock is check_console_clock()'s. */
		to = from != NULL ? strstr(from, ", S1 ") : NULL;
		if (to == NULL || strstr(from, ", flags: 5, S1 ") == NULL) {
			expect(0, "a Lap line without its clock or flags");
			break;
		}
		memmove(from, to, strlen(to) + 1);
		if (n < 6 && strcmp(line, want[n]) != 0) {
			fprintf(stderr, "got  %swant %s", line, want[n]);
			expect(0, "a Lap line is not the stock server's");
		}
		n++;
	}
	fclose(f);
	expect(n == 6, "not one Lap line for each split and the lap");
	server_free(s);
	free(s);
}

int
main(void)
{
	check_console_clock();
	check_console_lines();
	check_live_order();
	check_boundaries();
	check_before_green();
	check_formation_lap(0);
	check_formation_lap(1);
	check_finish();
	check_results_record();
	if (failed)
		return 1;
	puts("PASS: live race order follows sector progress and preserves classification boundaries");
	return 0;
}
