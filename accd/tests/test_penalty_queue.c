/*
 * Penalty queue eviction: once a car has ACC_MAX_PENALTIES entries a
 * new one drops the oldest served entry, never a live penalty while a
 * served one is left to drop.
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
	int i, live_dt = 0;

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		return 1;
	}
	server_init(s);
	s->cars[0].used = 1;
	s->cars[0].driver_count = 1;
	q = &s->cars[0].race.pen;

	if (penalty_enqueue(s, 0, EXE_DT, 1, 0, 1, 0, 0) < 0) {
		fprintf(stderr, "FAIL: DT not queued\n");
		return 1;
	}
	for (i = 0; i < ACC_MAX_PENALTIES; i++)
		(void)penalty_enqueue(s, 0, EXE_RBL, 1, 0, 0, 0, 0);
	for (i = 0; i < q->count; i++)
		if (q->slots[i].kind == PEN_DT && !q->slots[i].served)
			live_dt = 1;
	server_free(s);
	free(s);
	if (!live_dt) {
		fprintf(stderr, "FAIL: a full queue evicted the live DT\n");
		return 1;
	}
	printf("PASS: a full penalty queue keeps its live penalty\n");
	return 0;
}
