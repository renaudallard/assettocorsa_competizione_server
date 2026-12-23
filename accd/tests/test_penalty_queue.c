/*
 * Once a car had ACC_MAX_PENALTIES penalties, a new one drops the oldest
 * from the queue and is its open penalty like any other.
 */

#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

#include "penalty.h"
#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

int
main(void)
{
	struct Server *s;
	struct PenaltyQueue *q;
	int i, open = 0, live_dt;

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		return 1;
	}
	server_init(s);
	s->cars[0].used = 1;
	s->cars[0].driver_count = 1;
	q = &s->cars[0].race.pen;

	for (i = 0; i < ACC_MAX_PENALTIES; i++) {
		(void)penalty_enqueue(s, 0, EXE_SG10, 8, 3, 0, 0,
		    REASON_RACE_CONTROL);
		penalty_serve(s, 0);
	}
	if (penalty_enqueue(s, 0, EXE_DT, 8, 3, 0, 0,
	    REASON_RACE_CONTROL) < 0) {
		fprintf(stderr, "FAIL: DT not queued\n");
		return 1;
	}
	for (i = 0; i < q->count; i++)
		open += !q->slots[i].served;
	live_dt = q->count == ACC_MAX_PENALTIES && open == 1 &&
	    q->slots[ACC_MAX_PENALTIES - 1].kind == PEN_DT &&
	    penalty_open(q) == ACC_MAX_PENALTIES - 1;
	server_free(s);
	free(s);
	if (!live_dt) {
		fprintf(stderr, "FAIL: a full queue lost the open DT\n");
		return 1;
	}
	printf("PASS: a full penalty queue keeps its live penalty\n");
	return 0;
}
