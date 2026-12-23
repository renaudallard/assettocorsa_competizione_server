/*
 * What a results file says about the penalties of a race, every one that
 * a car had with the laps that were left to serve it, and about the times
 * that a car does not have.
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
#include "io.h"
#include "penalty.h"
#include "prim.h"
#include "results.h"
#include "session.h"
#include "state.h"

#include "race.h"
#include "results_file.h"

static int failed;

/* The file has these penalties, in this order, and no others. */
static void
penalties(struct Server *s, const char *name, const char *want)
{
	char list[4096];
	const char *a, *b;

	(void)results_write(s);
	if ((a = strstr(results_text(), "\"penalties\": [")) == NULL ||
	    (b = strstr(a, "\n  ],")) == NULL) {
		fprintf(stderr, "FAIL: %s: no list of penalties\n", name);
		failed = 1;
		return;
	}
	a += strlen("\"penalties\": [");
	(void)snprintf(list, sizeof(list), "%.*s", (int)(b - a), a);
	if (strcmp(list, want) != 0) {
		fprintf(stderr, "FAIL: %s: got%s\nwanted%s\n", name, list,
		    want);
		failed = 1;
	}
}

/* Every car with a penalty in the file has a line there too. */
static void
lines(struct Server *s, const char *name, int want)
{
	const char *text, *p, *end;
	char car[32];
	int n = 0;

	(void)results_write(s);
	text = results_text();
	if ((end = strstr(text, "\"laps\": [")) == NULL)
		end = text;
	for (p = end; (p = strstr(p, "{ \"carId\": ")) != NULL; n++) {
		const char *found;

		p += strlen("{ ");
		(void)snprintf(car, sizeof(car), "%.*s",
		    (int)strcspn(p, ","), p);
		if ((found = strstr(text, car)) == NULL || found > end) {
			fprintf(stderr, "FAIL: %s: no line for the car with "
			    "%s\n", name, car);
			failed = 1;
		}
	}
	if (n != want) {
		fprintf(stderr, "FAIL: %s: %d penalties\n", name, n);
		failed = 1;
	}
}

static void
lap(struct Server *s, struct Conn *c, int n)
{
	split(s, c, 0, n * 120000 - 80000);
	(void)cross(s, c, 120000, n * 120000, 0, -1);
}

static void
check_race(void)
{
	struct Server *s;
	struct Conn *c[4];
	struct ByteBuf b;
	int fd[4];

	s = setup(10, 4, c, fd);

	/* One replaced by a disqualification, which stays. */
	report(s, c[0], 0, EXE_DT, 3);
	lap(s, c[0], 1);
	lap(s, c[0], 2);
	report(s, c[0], 0, EXE_SG10, 3);
	lap(s, c[0], 3);

	/* One served, then a second one that is still open. */
	lap(s, c[1], 1);
	report(s, c[1], 3, EXE_DT, 3);
	lap(s, c[1], 2);
	bb_init(&b);
	(void)wr_u8(&b, 0x42);
	(void)wr_u64(&b, 0);
	(void)h_lap_tick(s, c[1], b.data, b.wpos);
	bb_free(&b);
	report(s, c[1], 3, EXE_SG30, 3);

	/* The first lap was not even done. */
	report(s, c[2], 10, EXE_DQ, 0);

	/* Time penalties have a list of their own. */
	report(s, c[3], 0, EXE_TP, 5);

	penalties(s, "race",
	    "\n    { \"carId\": 1001, \"driverIndex\": 0, "
	    "\"reason\": \"Cutting\", \"penalty\": \"DriveThrough\", "
	    "\"penaltyValue\": 1, \"violationInLap\": 0, "
	    "\"clearedInLap\": 2 },"
	    "\n    { \"carId\": 1001, \"driverIndex\": 0, "
	    "\"reason\": \"Cutting\", \"penalty\": \"Disqualified\", "
	    "\"penaltyValue\": 0, \"violationInLap\": 2, "
	    "\"clearedInLap\": 0 },"
	    "\n    { \"carId\": 1002, \"driverIndex\": 0, "
	    "\"reason\": \"PitSpeeding\", \"penalty\": \"DriveThrough\", "
	    "\"penaltyValue\": 2, \"violationInLap\": 1, "
	    "\"clearedInLap\": 1 },"
	    "\n    { \"carId\": 1002, \"driverIndex\": 0, "
	    "\"reason\": \"PitSpeeding\", \"penalty\": \"StopAndGo_30\", "
	    "\"penaltyValue\": 3, \"violationInLap\": 1, "
	    "\"clearedInLap\": 0 },"
	    "\n    { \"carId\": 1003, \"driverIndex\": 0, "
	    "\"reason\": \"WrongWay\", \"penalty\": \"Disqualified\", "
	    "\"penaltyValue\": 0, \"violationInLap\": -1, "
	    "\"clearedInLap\": -1 }");
	teardown(s, 4, fd);
}

/* Cars that got a penalty and left before their first lap. */
static void
check_departed(void)
{
	struct Server *s;
	struct Conn *c[3];
	int fd[3];

	s = setup(10, 3, c, fd);
	report(s, c[0], 10, EXE_DQ, 0);
	report(s, c[1], 0, EXE_TP, 5);
	conn_drop(s, c[0]);
	conn_drop(s, c[1]);
	lines(s, "departed", 2);
	(void)results_write(s);
	if (strstr(results_text(), "\"penaltyValue\": 5, "
	    "\"violationInLap\": -1, \"clearedInLap\": -1 }") == NULL) {
		fprintf(stderr, "FAIL: lap of a time penalty\n");
		failed = 1;
	}
	teardown(s, 3, fd);
}

/* More penalties than a driver ever gets on a real server. */
static void
check_many(void)
{
	struct Server *s;
	struct Conn *c[1];
	struct ByteBuf b;
	int fd[1], i;

	s = setup(10, 1, c, fd);
	bb_init(&b);
	(void)wr_u8(&b, 0x42);
	(void)wr_u64(&b, 0);
	for (i = 0; i < 20; i++) {
		report(s, c[0], 3, EXE_DT, 3);
		(void)h_lap_tick(s, c[0], b.data, b.wpos);
	}
	bb_free(&b);
	lines(s, "many", 20);
	teardown(s, 1, fd);
}

static void
check_times(void)
{
	static const char *const want[] = {
	    "\"bestlap\": 120000,",
	    /* The first car has a lap with one sector. */
	    "\"lastLap\": 120000,\n          \"lastSplits\": [30000],\n"
	    "          \"bestLap\": 120000,\n"
	    "          \"bestSplits\": [30000, 2147483647, 2147483647],\n"
	    "          \"totalTime\": 120000,",
	    /* The second one cut the track on its only lap. */
	    "\"lastLap\": 121000,\n          \"lastSplits\": [30000],\n"
	    "          \"bestLap\": 2147483647,\n"
	    "          \"bestSplits\": [2147483647, 2147483647, 2147483647],",
	    /* The third one never left the pits. */
	    "\"lastLap\": 2147483647,\n          \"lastSplits\": [],\n"
	    "          \"bestLap\": 2147483647,\n"
	    "          \"bestSplits\": [2147483647, 2147483647, 2147483647],\n"
	    "          \"totalTime\": 2147483647,",
	    "\"isValidForBest\": true, \"splits\": [30000] }"
	};
	const char *text;
	struct Server *s;
	struct Conn *c[3];
	size_t i;
	int fd[3];

	s = setup(4, 3, c, fd);
	lap(s, c[0], 1);
	split(s, c[1], 0, 40000);
	(void)cross(s, c[1], 121000, 121000, CUT, -1);
	(void)results_write(s);
	text = results_text();
	for (i = 0; i < sizeof(want) / sizeof(want[0]); i++)
		if (strstr(text, want[i]) == NULL) {
			fprintf(stderr, "FAIL: times: not in the file:\n%s\n",
			    want[i]);
			failed = 1;
		}
	teardown(s, 3, fd);

	/* A session without any lap has no best one. */
	s = setup(4, 1, c, fd);
	(void)results_write(s);
	if (strstr(results_text(), "\"bestlap\": 2147483647,\n    "
	    "\"bestSplits\": [2147483647, 2147483647, 2147483647],") == NULL) {
		fprintf(stderr, "FAIL: times: best lap of an empty session\n");
		failed = 1;
	}
	teardown(s, 1, fd);
}

int
main(void)
{
	results_enter();
	check_race();
	check_departed();
	check_many();
	check_times();
	results_leave();
	if (failed)
		return 1;
	printf("PASS: the results file has every penalty and unset times\n");
	return 0;
}
