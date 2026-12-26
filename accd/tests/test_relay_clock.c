/*
 * A relayed car's timestamp in the receiver's clock (relay_clock.c):
 * two games whose clocks are 7 s apart, their packets 20 and 40 ms on
 * the way, sent at their own 55 ms pace: the delta is the 7 s exactly,
 * and a packet 380 ms late leaves it there.  A clock that goes back, or
 * one stamp far ahead, is out of the delta with the next packet.
 */

#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static int failed;

static void
expect(const char *what, long got, long want, long slack)
{
	if (got < want - slack || got > want + slack) {
		fprintf(stderr, "FAIL %s: %ld, want %ld (+-%ld)\n", what, got,
		    want, slack);
		failed = 1;
	}
}

/* `c`'s game, its clock `behind` ms behind the server's, sends at `sent`. */
static void
arrive(struct Conn *c, uint64_t sent, long behind, long latency)
{
	uint64_t arrival = sent + (uint64_t)latency;

	relay_clock_note(c, (uint32_t)(sent - (uint64_t)behind), arrival);
}

int
main(void)
{
	struct Conn *a = calloc(1, sizeof(*a)), *b = calloc(1, sizeof(*b));
	uint64_t t;

	if (a == NULL || b == NULL)
		return 1;
	/* Nothing heard yet: no delta. */
	expect("none yet", relay_clock_delta(a, b, 1000000), 0, 0);

	a->best_rtt_ms = a->avg_rtt_ms = 40;
	b->best_rtt_ms = b->avg_rtt_ms = 80;
	/* a behind by 10 s, b by 3 s: a's clock - b's = -7000. */
	for (t = 1000000; t < 1003000; t += 55) {
		arrive(a, t, 10000, 20);
		arrive(b, t + 31, 3000, 40);

		expect("delta", relay_clock_delta(a, b, t + 71), -7000, 0);
	}
	arrive(a, t, 10000, 400);
	expect("after a late one", relay_clock_delta(a, b, t + 400), -7000, 0);

	/* a's clock goes back by 230 s, then has one stamp 60 s ahead. */
	arrive(a, t + 500, 240000, 20);
	expect("clock back", relay_clock_delta(a, b, t + 520), -237000, 0);
	arrive(a, t + 555, 180000, 20);
	arrive(a, t + 610, 240000, 20);
	expect("one stamp ahead", relay_clock_delta(a, b, t + 630), -237000, 0);

	if (!failed)
		printf("test_relay_clock: ok\n");
	return failed;
}
