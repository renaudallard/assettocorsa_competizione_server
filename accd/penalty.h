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
 * penalty.h: penalties per car.
 *
 * A car has at most one open penalty, the last entry of its
 * PenaltyQueue (state.h). The entries before it are closed and only
 * kept for the results file. Time penalties are one total apart from
 * the queue.
 */

#ifndef ACCD_PENALTY_H
#define ACCD_PENALTY_H

#include <stdint.h>

#include "state.h"

/* Convert a chat command suffix (e.g. "tp5", "tp5c") to enum. */
int	penalty_kind_from_string(const char *cmd);

/*
 * Exe penalty kind values used by FUN_140125f50 (param_5), 0..7:
 * 1=DriveThrough, 2=StopAndGo10, 3=StopAndGo20, 4=StopAndGo30,
 * 5=PostRaceTime, 6=Disqualified, 7=RemoveBestLaptime. A client
 * reports kind 0 for a cut that gained 20 s or more, it only counts as a
 * second penalty. Kind 7 is qualifying-/hot-lap-mode-only and clears
 * the car's best lap time. It stays the open penalty of the car.
 */
enum penalty_exe_kind {
	EXE_NONE = 0,
	EXE_DT   = 1,
	EXE_SG10 = 2,
	EXE_SG20 = 3,
	EXE_SG30 = 4,
	EXE_TP   = 5,
	EXE_DQ   = 6,
	EXE_RBL  = 7	/* RemoveBestLaptime — clears best_lap_ms */
};

/* Map our internal PEN_* enum to the exe penalty kind (1..6). */
uint8_t	penalty_exe_kind_of(uint8_t pen_kind);

/*
 * Give a car a penalty.
 *   exe_kind: 0..7 (see enum penalty_exe_kind)
 *   category: category of the report, 8 for race control
 *   value: laps left to serve it, or the seconds of a time penalty
 *   force: 1 = a second penalty disqualifies the car, where it otherwise
 *   gets a stop and go of 30 s
 *   collision: "c" variant of an admin command
 *   reason: enum penalty_reason for wire translation
 * Returns 0, or -1 when the penalty changes nothing.
 */
int	penalty_enqueue(struct Server *s, int car_id,
		uint8_t exe_kind, uint8_t category,
		int32_t value, int force,
		int collision, uint8_t reason);

/* Translate internal (kind, reason) to the 0..35
 * ServerMonitorPenaltyShortcut wire value. */
uint16_t
	penalty_wire_value(uint8_t kind, uint8_t reason);

/* True for the DT and SG kinds, the ones that a driver can serve. */
int	penalty_kind_is_dtsg(uint8_t kind);

/* Slot of the open penalty in the queue, or -1 if there is none. */
int	penalty_open(const struct PenaltyQueue *q);

/*
 * What the leaderboard shows for a car: the code of its open penalty,
 * with the laps left in value, else the code and seconds of its time
 * penalties. Returns 0 when it has neither.
 */
uint16_t
	penalty_shown(const struct PenaltyQueue *q, int32_t *value);

/* The driver served the open penalty, a DQ stays. */
void	penalty_serve(struct Server *s, int car_id);

/* Clear the open penalty of car_id, a DQ too (for /clear). */
void	penalty_clear(struct Server *s, int car_id);

/* Clear only time penalties for car_id, leaving DT/SG/DQ (for /cleartp). */
void	penalty_clear_tp(struct Server *s, int car_id);

/* Clear all pending penalties for every car (for /clear_all). */
void	penalty_clear_all(struct Server *s);

/* Return a human-readable name for a penalty kind. */
const char *
	penalty_name(uint8_t kind);

/* Time penalties of a car in ms, added to its race time at the end. */
uint32_t
	penalty_total_ms(const struct PenaltyQueue *q);

/*
 * Turn the pending drive-through or stop and go of a car that finished
 * its race into a time penalty (FUN_140127440): 30 s for a DT and 40,
 * 50 or 60 s for a SG, times the factor of the track.
 */
void	penalty_convert(struct Server *s, int car_id);

/* Build the chat string for a penalty issuance.  Suffix is chosen
 * from `reason` (e.g. " - cutting") unless `collision` is set, in
 * which case the collision suffix overrides. */
int	penalty_format_chat(char *out, size_t outsz,
		uint8_t kind, uint8_t reason, int collision, int car_num);

#endif /* ACCD_PENALTY_H */
