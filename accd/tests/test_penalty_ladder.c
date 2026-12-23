/*
 * What a second penalty does to the one a car already has. Each table is
 * a series of client reports with the penalty that the stock server
 * showed for the car after each of them, taken from its own traffic.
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

#include "chat.h"
#include "handlers.h"
#include "handshake.h"
#include "io.h"
#include "penalty.h"
#include "prim.h"
#include "session.h"
#include "state.h"

#include "board.h"
#include "race.h"

#define NSTEPS(a)	((int)(sizeof(a) / sizeof((a)[0])))

struct step {
	uint8_t	category, kind;
	int32_t	value;
	uint8_t	code, shown;
};

/* Cutting disqualifies at the second penalty, the rest gets a SG30. */
static const struct step cutting[] = {
	{0, EXE_DT, 3, 1, 3}, {0, EXE_SG10, 3, 5, 0},
	{0, EXE_SG20, 3, 5, 0}, {0, EXE_SG30, 3, 5, 0}
};
static const struct step cutting_sg[] = {
	{0, EXE_SG10, 3, 2, 3}, {0, EXE_SG10, 3, 5, 3}
};
static const struct step speeding[] = {
	{3, EXE_DT, 3, 7, 3}, {3, EXE_SG10, 3, 10, 0},
	{3, EXE_SG20, 3, 10, 0}, {3, EXE_SG30, 3, 10, 0}
};
static const struct step two_categories[] = {
	{0, EXE_DT, 3, 1, 3}, {3, EXE_DT, 3, 10, 3}
};
static const struct step mixed[] = {
	{0, EXE_DT, 3, 1, 3}, {1, EXE_TP, 4, 1, 3}, {2, EXE_TP, 5, 1, 3},
	{3, EXE_DT, 6, 10, 3}, {4, EXE_TP, 7, 10, 3}, {5, EXE_TP, 8, 10, 3},
	{6, EXE_TP, 9, 10, 3}, {7, EXE_TP, 10, 10, 3}, {8, EXE_DT, 11, 10, 3},
	{9, EXE_TP, 12, 10, 3}, {10, EXE_TP, 13, 10, 3}, {11, EXE_DT, 14, 10, 3}
};
static const struct step time_total[] = {
	{0, EXE_TP, 50, 14, 50}, {0, EXE_TP, 50, 14, 100},
	{0, EXE_TP, 50, 14, 150}, {0, EXE_TP, 50, 14, 200},
	{0, EXE_TP, 50, 14, 250}, {0, EXE_TP, 50, 19, 0}
};
/* A new disqualification replaces the old one, nothing else does. */
static const struct step disqualified[] = {
	{0, EXE_DT, 3, 1, 3}, {0, EXE_SG10, 3, 5, 0}, {0, EXE_SG20, 3, 5, 0},
	{0, EXE_SG30, 3, 5, 0}, {0, EXE_TP, 3, 5, 0}, {0, EXE_DQ, 3, 5, 0},
	{0, EXE_RBL, 3, 5, 0}, {1, EXE_TP, 3, 5, 0}, {2, EXE_TP, 3, 5, 0},
	{3, EXE_DT, 3, 5, 0}, {3, EXE_SG10, 3, 5, 0}, {3, EXE_SG20, 3, 5, 0},
	{3, EXE_SG30, 3, 5, 0}, {3, EXE_TP, 3, 5, 0}, {3, EXE_DQ, 3, 11, 0},
	{3, EXE_RBL, 3, 11, 0}, {4, EXE_TP, 3, 11, 0}, {4, EXE_DQ, 3, 20, 0},
	{5, EXE_TP, 3, 20, 0}, {5, EXE_DQ, 3, 21, 0}, {6, EXE_TP, 3, 21, 0},
	{6, EXE_DQ, 3, 21, 0}, {7, EXE_TP, 3, 21, 0}, {8, EXE_DT, 3, 21, 0},
	{8, EXE_SG10, 3, 21, 0}, {8, EXE_SG20, 3, 21, 0},
	{8, EXE_SG30, 3, 21, 0}, {8, EXE_TP, 3, 21, 0}, {8, EXE_DQ, 3, 19, 0},
	{9, EXE_TP, 3, 19, 0}, {10, EXE_TP, 3, 19, 0}, {10, EXE_DQ, 3, 22, 0},
	{11, EXE_DT, 3, 22, 0}, {11, EXE_SG30, 3, 22, 0},
	{11, EXE_TP, 3, 22, 0}, {11, EXE_DQ, 3, 26, 0}, {12, EXE_TP, 3, 26, 0},
	{12, EXE_DQ, 3, 28, 0}, {13, EXE_SG30, 3, 28, 0},
	{13, EXE_TP, 3, 28, 0}, {14, EXE_TP, 3, 28, 0}, {14, EXE_DQ, 3, 29, 0},
	{15, EXE_TP, 3, 29, 0}, {15, EXE_DQ, 3, 23, 0}, {16, EXE_DT, 3, 23, 0},
	{16, EXE_SG30, 3, 23, 0}, {16, EXE_TP, 3, 23, 0},
	{16, EXE_DQ, 3, 32, 0}, {17, EXE_DT, 3, 32, 0},
	{17, EXE_SG30, 3, 32, 0}, {17, EXE_TP, 3, 32, 0}, {17, EXE_DQ, 3, 35, 0}
};
static const struct step wrong_way[] = {
	{17, EXE_DQ, 0, 35, 0}
};
/* A cut that gained 20 s or more, it is not in the recorded traffic. */
static const struct step long_cut[] = {
	{0, EXE_NONE, 0, 0, 0}, {0, EXE_DT, 3, 1, 3}, {0, EXE_NONE, 0, 4, 3},
	{0, EXE_NONE, 0, 5, 3}, {0, EXE_NONE, 0, 5, 3}
};
static const struct step long_cut_sg[] = {
	{3, EXE_SG10, 3, 8, 3}, {0, EXE_NONE, 0, 5, 3}
};
static const struct step start_speed[] = {
	{16, EXE_DT, 3, 30, 3}, {3, EXE_DQ, 0, 11, 0}
};

static int failed;

static void
expect(int cond, const char *what, const char *name)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s: %s\n", name, what);
		failed = 1;
	}
}

/* The penalty the leaderboard shows for a car. */
static int
shows(struct Server *s, int idx, uint8_t code, uint8_t value)
{
	struct board board;
	int i;

	board_get(s, 0, &board);
	for (i = 0; i < board.n; i++)
		if (board.cars[i].car_id == ACC_CAR_ID_BASE + idx)
			return board.cars[i].penalty == code &&
			    board.cars[i].value == value;
	return 0;
}

static void
check_steps(const char *name, const struct step *step, int n)
{
	char what[64];
	struct Server *s;
	struct Conn *c[2];
	int fd[2], i;

	s = setup(10, 2, c, fd);
	for (i = 0; i < n; i++) {
		report(s, c[0], step[i].category, step[i].kind,
		    step[i].value);
		(void)snprintf(what, sizeof(what),
		    "wrong penalty after report %d", i + 1);
		expect(shows(s, 0, step[i].code, step[i].shown), what, name);
	}
	teardown(s, 2, fd);
}

static void
served(struct Server *s, struct Conn *c)
{
	struct ByteBuf b;

	bb_init(&b);
	(void)wr_u8(&b, 0x42);
	(void)wr_u64(&b, 0);
	(void)h_lap_tick(s, c, b.data, b.wpos);
	bb_free(&b);
}

/* Serving, or clearing, the open penalty leaves the time penalties. */
static void
check_close(void)
{
	static const char name[] = "closed penalty";
	struct Server *s;
	struct Conn *c[2];
	int fd[2];

	s = setup(10, 2, c, fd);
	report(s, c[0], 0, EXE_DT, 3);
	report(s, c[0], 0, EXE_TP, 15);
	expect(shows(s, 0, 1, 3), "drive-through hidden by time", name);
	split(s, c[0], 0, 40000);
	(void)cross(s, c[0], 120000, 120000, 0, fd[1]);
	expect(shows(s, 0, 1, 2), "lap not counted down", name);
	served(s, c[0]);
	expect(shows(s, 0, 14, 15), "time penalty not shown", name);

	/* The ladder starts again, with a warning first. */
	report(s, c[0], 0, EXE_DT, 3);
	expect(shows(s, 0, 1, 3), "drive-through after a served one", name);

	report(s, c[0], 10, EXE_DQ, 0);
	served(s, c[0]);
	expect(s->cars[0].race.disqualified && shows(s, 0, 22, 0) &&
	    s->cars[0].race.position == 2,
	    "client lifted its disqualification", name);
	penalty_clear(s, 0);
	expect(!s->cars[0].race.disqualified && shows(s, 0, 14, 15) &&
	    s->cars[0].race.position == 1,
	    "cleared car not back in its place", name);
	penalty_clear_tp(s, 0);
	expect(shows(s, 0, 0, 0), "time penalty not cleared", name);
	teardown(s, 2, fd);
}

/*
 * A removed best lap follows the same rules, though it is not in the
 * recorded traffic: it stays the open penalty, and one for cutting on
 * top of another penalty disqualifies unless allowAutoDQ is off.
 */
static void
check_best_lap(void)
{
	static const char name[] = "removed best lap";
	struct Server *s;
	struct Conn *c[2];
	int fd[2];

	s = setup(4, 2, c, fd);
	report(s, c[0], 0, EXE_RBL, 0);
	expect(shows(s, 0, 6, 0), "not shown", name);
	report(s, c[0], 3, EXE_SG30, 3);
	expect(shows(s, 0, 6, 0), "replaced by a stop and go", name);
	served(s, c[0]);
	expect(shows(s, 0, 0, 0), "not cleared by the client", name);
	report(s, c[0], 3, EXE_SG30, 3);
	expect(shows(s, 0, 10, 3), "stop and go after it not shown", name);
	report(s, c[1], 3, EXE_SG30, 3);
	report(s, c[1], 3, EXE_RBL, 0);
	expect(shows(s, 1, 10, 3), "speeding again changed it", name);
	s->allow_auto_dq = 0;
	report(s, c[1], 0, EXE_RBL, 0);
	expect(shows(s, 1, 10, 3), "disqualified without allowAutoDQ", name);
	s->allow_auto_dq = 1;
	report(s, c[1], 0, EXE_RBL, 0);
	expect(shows(s, 1, 5, 3), "cutting did not disqualify", name);
	teardown(s, 2, fd);
}

/* An administrator sees that the command ran even if it changes nothing. */
static void
check_announced(void)
{
	char reply[128] = "";
	struct Server *s;
	struct Conn *c[2];
	int fd[2];

	s = setup(10, 2, c, fd);
	s->cars[0].race_number = 7;
	report(s, c[0], 10, EXE_DQ, 0);
	chat_do_penalty(s, c[1], "dt", " 7", 0, reply, sizeof(reply));
	expect(reply[0] != '\0' && shows(s, 0, 22, 0),
	    "wrong reply to /dt for a disqualified car", "command");
	teardown(s, 2, fd);
}

/* Three laps to serve it, laps through the pits do not count. */
static void
check_deadline(void)
{
	static const char name[] = "deadline";
	struct Server *s;
	struct Conn *c[2];
	int fd[2], lap;

	s = setup(10, 2, c, fd);
	report(s, c[0], 3, EXE_SG30, 3);
	for (lap = 1; lap <= 4; lap++) {
		expect(!s->cars[0].race.disqualified,
		    "disqualified too early", name);
		split(s, c[0], 0, lap * 120000 + 40000);
		(void)cross(s, c[0], 120000, lap * 120000,
		    lap == 2 ? INLAP : 0, fd[1]);
	}
	expect(s->cars[0].race.disqualified && shows(s, 0, 11, 0),
	    "not disqualified for the same reason", name);

	/* A SG30 that replaced a DT has no deadline. */
	report(s, c[1], 3, EXE_DT, 3);
	report(s, c[1], 3, EXE_SG30, 3);
	for (lap = 1; lap <= 4; lap++) {
		split(s, c[1], 0, lap * 120000 + 40000);
		(void)cross(s, c[1], 120000, lap * 120000, 0, fd[0]);
	}
	expect(!s->cars[1].race.disqualified, "disqualified", name);
	teardown(s, 2, fd);
}

int
main(void)
{
	check_steps("cutting", cutting, NSTEPS(cutting));
	check_steps("cutting again", cutting_sg, NSTEPS(cutting_sg));
	check_steps("speeding", speeding, NSTEPS(speeding));
	check_steps("two categories", two_categories, NSTEPS(two_categories));
	check_steps("mixed", mixed, NSTEPS(mixed));
	check_steps("time total", time_total, NSTEPS(time_total));
	check_steps("disqualified", disqualified, NSTEPS(disqualified));
	check_steps("wrong way", wrong_way, NSTEPS(wrong_way));
	check_steps("start speed", start_speed, NSTEPS(start_speed));
	check_steps("long cut", long_cut, NSTEPS(long_cut));
	check_steps("long cut after a stop and go", long_cut_sg,
	    NSTEPS(long_cut_sg));
	check_best_lap();
	check_announced();
	check_close();
	check_deadline();
	if (failed)
		return 1;
	printf("PASS: a second penalty replaces the first like on the stock "
	    "server\n");
	return 0;
}
