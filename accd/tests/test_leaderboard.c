/*
 * The leaderboard record carries the ballast and restrictor of a car
 * and, in a race, the race time of each of its drivers. A penalty only
 * shows in the last two bytes.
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
#include "monitor.h"
#include "penalty.h"
#include "prim.h"
#include "session.h"
#include "state.h"

#include "board.h"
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

/* The record of a car at the end of the reply about its laps. */
static void
garage(struct Server *s, struct Conn *c, int fd, struct board_car *car)
{
	unsigned char buf[512];
	struct ByteBuf b;
	struct Reader r;
	ssize_t n;

	while (read(fd, buf, sizeof(buf)) > 0)
		;
	bb_init(&b);
	(void)wr_u8(&b, 0x55);
	(void)wr_u8(&b, 0);
	(void)wr_u16(&b, ACC_CAR_ID_BASE);
	(void)wr_u32(&b, 0);
	(void)h_load_setup(s, c, b.data, b.wpos);
	bb_free(&b);
	/* Length, 0x56, session, car and one lap of 22 bytes come first. */
	if ((n = read(fd, buf, sizeof(buf))) <= 30 || buf[2] != 0x56)
		board_die("no reply about the laps");
	rd_init(&r, buf + 30, (size_t)n - 30);
	board_car(&r, 0, car);
	if (rd_remaining(&r) != 0)
		board_die("trailing bytes in the reply about the laps");
}

static void
check_record(uint8_t type, const char *stype)
{
	struct board board;
	struct board_car garage_car;
	struct Server *s;
	struct Conn *c[2];
	int fd[2], race = type == 10;

	s = setup(type, 2, c, fd);
	s->cars[0].driver_count = 2;
	s->cars[0].race.driver_stint_ms[0] = 317062;
	s->cars[0].race.driver_stint_ms[1] = 61000;
	s->cars[1].ballast_kg = -5;
	s->cars[1].restrictor = 0.05f;
	split(s, c[0], 0, 40000);
	(void)cross(s, c[0], 120000, 130000, 0, fd[1]);

	board_get(s, 0, &board);
	expect(board.n == 2 && board.cars[0].car_id == ACC_CAR_ID_BASE &&
	    board.cars[0].laps == 1 && board.cars[0].time == 130000 &&
	    board.cars[0].split == 0 && board.cars[1].laps == 0,
	    "wrong cars or laps", stype);
	expect(board.cars[0].ballast == 0 && board.cars[0].restrictor == 0.0f,
	    "ballast shown for a car without any", stype);
	expect(board.cars[1].ballast == -5 &&
	    board.cars[1].restrictor == 0.05f,
	    "ballast or restrictor missing", stype);
	if (race)
		expect(board.cars[0].ntimes == 2 &&
		    board.cars[0].driver_time[0] == 317062.0f &&
		    board.cars[0].driver_time[1] == 61000.0f &&
		    board.cars[1].ntimes == 1 &&
		    board.cars[1].driver_time[0] == 0.0f,
		    "wrong driver times", stype);
	else
		expect(board.cars[0].ntimes == 0 && board.cars[1].ntimes == 0,
		    "driver times outside a race", stype);

	/* One penalty from the client and one from an administrator. */
	report(s, c[0], 0, EXE_DT, 3);
	expect(penalty_enqueue(s, 1, EXE_SG10, 8, 3, 0, 0,
	    REASON_RACE_CONTROL) >= 0, "no penalty queued", stype);
	board_get(s, 0, &board);
	expect(board.cars[0].penalty == 1 && board.cars[0].value == 3,
	    "drive-through not shown", stype);
	expect(board.cars[1].penalty == 16 && board.cars[1].value == 3,
	    "stop and go not shown", stype);
	expect(board.cars[0].ballast == 0 && board.cars[0].restrictor == 0.0f &&
	    board.cars[1].ballast == -5 && board.cars[1].restrictor == 0.05f,
	    "penalty sent as ballast", stype);
	if (race)
		expect(board.cars[0].ntimes == 2 &&
		    board.cars[0].driver_time[0] == 317062.0f &&
		    board.cars[1].ntimes == 1 &&
		    board.cars[1].driver_time[0] == 0.0f,
		    "penalty sent as a driver time", stype);

	garage(s, c[1], fd[1], &garage_car);
	expect(garage_car.car_id == ACC_CAR_ID_BASE &&
	    garage_car.ntimes == (race ? 2 : 0) &&
	    garage_car.penalty == 1 && garage_car.value == 3,
	    "wrong record after the laps of a car", stype);
	teardown(s, 2, fd);
}

/* Monitors get the code of the leaderboard, not a number of our own. */
static void
check_monitor(void)
{
	static const unsigned char want[] = {
		PB_LBE_CURRENT_PENALTY << 3, 1,
		PB_LBE_CURRENT_PENALTY_VALUE << 3, 3
	};
	/* A promoted stop and go counts below 0, shown as one byte. */
	static const unsigned char below[] = {
		PB_LBE_CURRENT_PENALTY << 3, 18,
		PB_LBE_CURRENT_PENALTY_VALUE << 3, 0xff, 0x01
	};
	struct ByteBuf b;
	struct Server *s;
	struct Conn *c[1];
	size_t i;
	int fd[1], found = 0;

	s = setup(10, 1, c, fd);
	report(s, c[0], 0, EXE_DT, 3);
	bb_init(&b);
	expect(monitor_build_leaderboard(&b, s) == 0, "not written", "monitor");
	for (i = 0; i + sizeof(want) <= b.wpos; i++)
		if (memcmp(b.data + i, want, sizeof(want)) == 0)
			found = 1;
	expect(found, "drive-through not shown", "monitor");
	bb_free(&b);

	(void)penalty_enqueue(s, 0, EXE_SG10, 8, 3, 0, 0, REASON_RACE_CONTROL);
	split(s, c[0], 0, 40000);
	(void)cross(s, c[0], 120000, 130000, 0, fd[0]);
	bb_init(&b);
	expect(monitor_build_leaderboard(&b, s) == 0, "not written", "monitor");
	for (i = 0, found = 0; i + sizeof(below) <= b.wpos; i++)
		if (memcmp(b.data + i, below, sizeof(below)) == 0)
			found = 1;
	expect(found, "wrong value below 0", "monitor");
	bb_free(&b);
	teardown(s, 1, fd);
}

int
main(void)
{
	check_record(10, "race");
	check_record(4, "qualifying");
	check_monitor();
	if (failed)
		return 1;
	printf("PASS: leaderboard records carry ballast and driver times\n");
	return 0;
}
