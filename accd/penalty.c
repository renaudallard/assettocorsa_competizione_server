/*
 * Copyright (c) 2025-2026 Renaud Allard
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */
/*
 * penalty.c -- penalty queue per car.
 *
 * The actual auto-penalty detection (pit speeding, off-track,
 * etc.) lives in handlers.c phase 9; this module just owns the
 * data structure and the chat-command-driven assignments.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "log.h"
#include "penalty.h"
#include "session.h"
#include "state.h"

int
penalty_kind_from_string(const char *cmd)
{
	if (cmd == NULL)
		return PEN_NONE;
	if (strcmp(cmd, "tp5") == 0)	return PEN_TP5;
	if (strcmp(cmd, "tp5c") == 0)	return PEN_TP5;
	if (strcmp(cmd, "tp15") == 0)	return PEN_TP15;
	if (strcmp(cmd, "tp15c") == 0)	return PEN_TP15;
	if (strcmp(cmd, "dt") == 0)	return PEN_DT;
	if (strcmp(cmd, "dtc") == 0)	return PEN_DTC;
	if (strcmp(cmd, "sg10") == 0)	return PEN_SG10;
	if (strcmp(cmd, "sg10c") == 0)	return PEN_SG10C;
	if (strcmp(cmd, "sg20") == 0)	return PEN_SG20;
	if (strcmp(cmd, "sg20c") == 0)	return PEN_SG20C;
	if (strcmp(cmd, "sg30") == 0)	return PEN_SG30;
	if (strcmp(cmd, "sg30c") == 0)	return PEN_SG30C;
	if (strcmp(cmd, "dq") == 0)	return PEN_DQ;
	return PEN_NONE;
}

uint8_t
penalty_exe_kind_of(uint8_t pen_kind)
{
	switch (pen_kind) {
	case PEN_DT:
	case PEN_DTC:		return EXE_DT;
	case PEN_SG10:
	case PEN_SG10C:		return EXE_SG10;
	case PEN_SG20:
	case PEN_SG20C:		return EXE_SG20;
	case PEN_SG30:
	case PEN_SG30C:		return EXE_SG30;
	case PEN_TP5:
	case PEN_TP15:		return EXE_TP;
	case PEN_DQ:		return EXE_DQ;
	default:		return EXE_NONE;
	}
}

/*
 * Translate exe_kind + collision flag to our internal PEN_* enum so
 * the entries of the queue carry the right kind for leaderboard
 * rendering.  Collision only distinguishes /dt vs /dtc (and /sgXX vs
 * /sgXXc); all others ignore collision.
 */
static uint8_t
penalty_pen_kind_of(uint8_t exe_kind, int collision)
{
	switch (exe_kind) {
	case EXE_DT:	return collision ? PEN_DTC  : PEN_DT;
	case EXE_SG10:	return collision ? PEN_SG10C : PEN_SG10;
	case EXE_SG20:	return collision ? PEN_SG20C : PEN_SG20;
	case EXE_SG30:	return collision ? PEN_SG30C : PEN_SG30;
	case EXE_DQ:	return PEN_DQ;
	case EXE_RBL:	return PEN_RBL;
	default:	return PEN_NONE;
	}
}

int
penalty_open(const struct PenaltyQueue *q)
{
	if (q->count == 0 || q->slots[q->count - 1].served)
		return -1;
	return q->count - 1;
}

/* The oldest closed penalty makes room for a new one in a full queue. */
static void
penalty_add(struct CarEntry *car, uint8_t kind, uint8_t category,
    uint8_t reason, int32_t value)
{
	struct PenaltyQueue *q = &car->race.pen;
	struct PenaltyEntry *p;

	if (q->count == ACC_MAX_PENALTIES) {
		memmove(&q->slots[0], &q->slots[1],
		    (ACC_MAX_PENALTIES - 1) * sizeof(q->slots[0]));
		q->count--;
	}
	p = &q->slots[q->count++];
	memset(p, 0, sizeof(*p));
	p->kind = kind;
	p->category = category;
	p->reason = reason;
	p->laps_remaining = value;
	p->driver_index = car->current_driver_index;
	/* The laps closed before the violation, as FUN_140129b10 counts. */
	p->violation_lap = (int16_t)car->race.lap_count;
	p->cleared_lap = -1;
	if (kind == PEN_DQ)
		car->race.disqualified = 1;
}

/*
 * Close the open penalty of a car, which was served, cleared or replaced
 * (FUN_140126b50). It stays in the queue for the results file.
 */
static void
penalty_close(struct CarEntry *car)
{
	struct PenaltyEntry *p;
	int i;

	if ((i = penalty_open(&car->race.pen)) < 0)
		return;
	p = &car->race.pen.slots[i];
	p->served = 1;
	p->cleared_lap = (int16_t)car->race.lap_count;
	if (p->kind == PEN_DQ)
		car->race.disqualified = 0;
}

/*
 * The rules of FUN_140125f50. A car has one open penalty and one total
 * of time penalties. A second penalty closes the open one and starts a
 * harder one with the category and lap of the new report.
 */
int
penalty_enqueue(struct Server *s, int car_id, uint8_t exe_kind,
    uint8_t category, int32_t value, int force, int collision,
    uint8_t reason)
{
	struct CarEntry *car;
	struct PenaltyQueue *q;
	uint8_t harder = force ? EXE_DQ : EXE_SG30;
	int i;

	if (car_id < 0 || car_id >= ACC_MAX_CARS || !s->cars[car_id].used)
		return -1;
	if (exe_kind > EXE_RBL)
		return -1;
	car = &s->cars[car_id];
	q = &car->race.pen;

	/* A missed mandatory pit stop only costs time unless forced. */
	if (exe_kind == EXE_DQ && !force &&
	    reason == REASON_IGNORED_MANDATORY_PIT) {
		exe_kind = EXE_TP;
		value = 130;
	}
	if (exe_kind == EXE_TP) {
		if (value < PEN_TIME_MAX - q->time_s) {
			q->time_s += value;
			session_recompute_standings(s);
			return 0;
		}
		log_info("car %d reached %d s of time penalties -> DQ", car_id,
		    PEN_TIME_MAX);
		exe_kind = EXE_DQ;
		category = 8;
		reason = REASON_RACE_CONTROL;
		value = 0;
	}

	if ((i = penalty_open(q)) >= 0) {
		uint8_t pending = penalty_exe_kind_of(q->slots[i].kind);

		if (exe_kind == EXE_DQ) {
			value = 0;
		} else if (pending == EXE_DT) {
			/*
			 * A heavier penalty on top of a DT has no laps left,
			 * the next one counts it to -1 and it never DQs.
			 */
			value = exe_kind <= EXE_DT ? 3 : 0;
			exe_kind = exe_kind <= EXE_DT ? EXE_SG30 : harder;
		} else if (pending == EXE_SG10 || pending == EXE_SG20 ||
		    (pending == EXE_SG30 && force)) {
			value = 3;
			exe_kind = harder;
		} else
			return -1;
		collision = 0;
		penalty_close(car);
	} else if (exe_kind == EXE_NONE)
		return -1;
	penalty_add(car, penalty_pen_kind_of(exe_kind, collision), category,
	    reason, value);
	if (exe_kind == EXE_DQ)
		session_recompute_standings(s);
	return 0;
}

int
penalty_kind_is_dtsg(uint8_t k)
{
	return k == PEN_DT  || k == PEN_DTC  ||
	    k == PEN_SG10 || k == PEN_SG10C ||
	    k == PEN_SG20 || k == PEN_SG20C ||
	    k == PEN_SG30 || k == PEN_SG30C;
}

uint16_t
penalty_shown(const struct PenaltyQueue *q, int32_t *value)
{
	uint16_t code = 0;
	int i;

	if ((i = penalty_open(q)) >= 0) {
		code = penalty_wire_value(q->slots[i].kind,
		    q->slots[i].reason);
		*value = q->slots[i].laps_remaining;
	}
	if (code == 0) {
		*value = q->time_s;
		if (q->time_s > 0)
			code = penalty_wire_value(PEN_TP5, REASON_NONE);
	}
	return code;
}

void
penalty_serve(struct Server *s, int car_id)
{
	const struct PenaltyQueue *q;
	int i;

	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	q = &s->cars[car_id].race.pen;
	if ((i = penalty_open(q)) >= 0 && q->slots[i].kind != PEN_DQ)
		penalty_close(&s->cars[car_id]);
}

void
penalty_clear(struct Server *s, int car_id)
{
	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	penalty_close(&s->cars[car_id]);
	/* A car that is no longer disqualified gets its place back. */
	session_recompute_standings(s);
}

void
penalty_clear_all(struct Server *s)
{
	int i;

	for (i = 0; i < ACC_MAX_CARS; i++) {
		if (!s->cars[i].used)
			continue;
		penalty_clear(s, i);
	}
}

void
penalty_clear_tp(struct Server *s, int car_id)
{
	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	s->cars[car_id].race.pen.time_s = 0;
	session_recompute_standings(s);
}

uint32_t
penalty_total_ms(const struct PenaltyQueue *q)
{
	return (uint32_t)q->time_s * 1000;
}

void
penalty_convert(struct Server *s, int car_id)
{
	const struct PenaltyQueue *q;
	uint8_t kind;
	int i, secs;

	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	q = &s->cars[car_id].race.pen;
	if ((i = penalty_open(q)) < 0 ||
	    !penalty_kind_is_dtsg(q->slots[i].kind))
		return;
	kind = q->slots[i].kind;
	switch (penalty_exe_kind_of(kind)) {
	case EXE_DT:
		secs = 30;
		break;
	case EXE_SG10:
		secs = 40;
		break;
	case EXE_SG20:
		secs = 50;
		break;
	default:
		secs = 60;
		break;
	}
	secs = (int)(track_penalty_factor(s->track) * (float)secs);
	log_info("car %d finished with a pending %s, adding %d s", car_id,
	    penalty_name(kind), secs);
	penalty_serve(s, car_id);
	(void)penalty_enqueue(s, car_id, EXE_TP, 0, secs, 1, 0,
	    REASON_NONE);
}

const char *
penalty_name(uint8_t kind)
{
	switch (kind) {
	case PEN_NONE:		return "none";
	case PEN_TP5:		return "5s time penalty";
	case PEN_TP15:		return "15s time penalty";
	case PEN_DT:		return "Drivethrough penalty";
	case PEN_DTC:		return "Drivethrough penalty";
	case PEN_SG10:		return "Stop and Go 10s penalty";
	case PEN_SG10C:		return "Stop and Go 10s penalty";
	case PEN_SG20:		return "Stop and Go 20s penalty";
	case PEN_SG20C:		return "Stop and Go 20s penalty";
	case PEN_SG30:		return "Stop and Go 30s penalty";
	case PEN_SG30C:		return "Stop and Go 30s penalty";
	case PEN_DQ:		return "Disqualified by Race Control";
	default:		return "?";
	}
}

/*
 * Map internal (kind, reason) to the 0..35 ServerMonitorPenaltyShortcut
 * wire value, byte-for-byte identical to kunos accServer.exe
 * FUN_1400f03b0 (the (kind, cat) → wire dispatcher).  Default for
 * unknown combos is 0 (No_Penalty).
 *
 * Notes on wire codes that are unrenderable on the AC2 client widget:
 *   - 27 (%Disqualified_ExceededDriverStintLimit) has '%' prefix that
 *     the AC2 config loader at FUN_1412a2d50:235 does NOT strip; the
 *     localized key lookup fails at the widget.
 *   - 33..35 (!DriveThrough/SG30/DQ_WrongPositionOnStart) have '!'
 *     prefix that FUN_1412a2d50:426-429 strips and DELETES the entry
 *     from the runtime penalty-shortcut hash map.
 * kunos emits these codes verbatim despite the client not rendering
 * the widget for them — accd matches that behaviour to keep the wire
 * byte-identical.  The chat banner via 0x2b reaches the player and
 * other-client leaderboard rendering does fail in the same way as
 * kunos for these specific combos.
 */
uint16_t
penalty_wire_value(uint8_t kind, uint8_t reason)
{
	/*
	 * kunos kind=5 (PostRaceTime) is universal: it produces wire 14
	 * regardless of cat.
	 */
	if (kind == PEN_TP5 || kind == PEN_TP15)
		return 14;

	switch (reason) {
	case REASON_CUTTING:
		switch (kind) {
		case PEN_DT: case PEN_DTC:	return 1;
		case PEN_SG10: case PEN_SG10C:	return 2;
		case PEN_SG20: case PEN_SG20C:	return 3;
		case PEN_SG30: case PEN_SG30C:	return 4;
		case PEN_DQ:			return 5;
		case PEN_RBL:			return 6;
		}
		break;
	case REASON_PIT_SPEEDING:
		switch (kind) {
		case PEN_DT: case PEN_DTC:	return 7;
		case PEN_SG10: case PEN_SG10C:	return 8;
		case PEN_SG20: case PEN_SG20C:	return 9;
		case PEN_SG30: case PEN_SG30C:	return 10;
		case PEN_DQ:			return 11;
		case PEN_RBL:			return 12;
		}
		break;
	case REASON_IGNORED_MANDATORY_PIT:
		if (kind == PEN_DQ) return 13;
		break;
	case REASON_RACE_CONTROL:
		switch (kind) {
		case PEN_DT: case PEN_DTC:	return 15;
		case PEN_SG10: case PEN_SG10C:	return 16;
		case PEN_SG20: case PEN_SG20C:	return 17;
		case PEN_SG30: case PEN_SG30C:	return 18;
		case PEN_DQ:			return 19;
		}
		break;
	case REASON_PIT_ENTRY:		if (kind == PEN_DQ) return 20; break;
	case REASON_PIT_EXIT:		if (kind == PEN_DQ) return 21; break;
	case REASON_WRONG_WAY:		if (kind == PEN_DQ) return 22; break;
	case REASON_LIGHTS_OFF:		if (kind == PEN_DQ) return 23; break;
	case REASON_IGNORED_DRIVER_STINT:
		switch (kind) {
		case PEN_DT: case PEN_DTC:	return 24;
		case PEN_SG30: case PEN_SG30C:	return 25;
		case PEN_DQ:			return 26;
		}
		break;
	case REASON_EXCEEDED_DRIVER_STINT_LIMIT:
		/*
		 * Per kunos FUN_1400f03b0 case 4 ('\r' = 13): wire 27 is
		 * emitted ONLY for kind=SG30, NOT for DQ.  Despite wire 27's
		 * label being "Disqualified_ExceededDriverStintLimit", the
		 * exe assigns it to the StopAndGo_30 column.  We mirror the
		 * exe verbatim.
		 */
		if (kind == PEN_SG30 || kind == PEN_SG30C) return 27;
		break;
	case REASON_DRIVER_RAN_NO_STINT:
		if (kind == PEN_DQ) return 28;
		break;
	case REASON_DAMAGED_CAR:
		if (kind == PEN_DQ) return 29;
		break;
	case REASON_SPEEDING_ON_START:
		switch (kind) {
		case PEN_DT: case PEN_DTC:	return 30;
		case PEN_SG30: case PEN_SG30C:	return 31;
		case PEN_DQ:			return 32;
		}
		break;
	case REASON_WRONG_POSITION_ON_START:
		switch (kind) {
		case PEN_DT: case PEN_DTC:	return 33;
		case PEN_SG30: case PEN_SG30C:	return 34;
		case PEN_DQ:			return 35;
		}
		break;
	}
	return 0;	/* No_Penalty */
}

int
penalty_format_chat(char *out, size_t outsz, uint8_t kind,
    uint8_t reason, int collision, int car_num)
{
	const char *suffix = "";

	if (collision) {
		suffix = " - causing a collision";
	} else {
		switch (reason) {
		case REASON_CUTTING:
			suffix = " - cutting";
			break;
		case REASON_PIT_SPEEDING:
			suffix = " - pit speeding";
			break;
		case REASON_IGNORED_MANDATORY_PIT:
			suffix = " - ignored mandatory pit";
			break;
		case REASON_PIT_ENTRY:
			suffix = " - pit entry infraction";
			break;
		case REASON_PIT_EXIT:
			suffix = " - pit exit infraction";
			break;
		case REASON_WRONG_WAY:
			suffix = " - wrong way";
			break;
		case REASON_LIGHTS_OFF:
			suffix = " - lights off";
			break;
		case REASON_IGNORED_DRIVER_STINT:
			suffix = " - ignored driver stint";
			break;
		case REASON_EXCEEDED_DRIVER_STINT_LIMIT:
			suffix = " - exceeded driver stint limit";
			break;
		case REASON_DRIVER_RAN_NO_STINT:
			suffix = " - driver ran no stint";
			break;
		case REASON_DAMAGED_CAR:
			suffix = " - damaged car";
			break;
		case REASON_SPEEDING_ON_START:
			suffix = " - speeding on start";
			break;
		case REASON_WRONG_POSITION_ON_START:
			suffix = " - wrong position on start";
			break;
		default:
			suffix = "";
			break;
		}
	}

	switch (kind) {
	case PEN_TP5:
		return snprintf(out, outsz,
		    "5s penalty for car #%d%s", car_num, suffix);
	case PEN_TP15:
		return snprintf(out, outsz,
		    "15s penalty for car #%d%s", car_num, suffix);
	case PEN_DT:
	case PEN_DTC:
		return snprintf(out, outsz,
		    "Drivethrough penalty for car #%d%s",
		    car_num, suffix);
	case PEN_SG10:
	case PEN_SG10C:
		return snprintf(out, outsz,
		    "Stop and Go 10s penalty for car #%d%s",
		    car_num, suffix);
	case PEN_SG20:
	case PEN_SG20C:
		return snprintf(out, outsz,
		    "Stop and Go 20s penalty for car #%d%s",
		    car_num, suffix);
	case PEN_SG30:
	case PEN_SG30C:
		return snprintf(out, outsz,
		    "Stop and Go 30s penalty for car #%d%s",
		    car_num, suffix);
	case PEN_DQ:
		if (reason == REASON_RACE_CONTROL || reason == REASON_NONE)
			return snprintf(out, outsz,
			    "Car #%d was disqualified by Race Control",
			    car_num);
		return snprintf(out, outsz,
		    "Car #%d was disqualified%s", car_num, suffix);
	default:
		return snprintf(out, outsz, "Penalty for car #%d", car_num);
	}
}
