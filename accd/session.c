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
 * session.c -- session phase machine.
 *
 * Implements the Kunos 7-level phase model from FUN_14012e810
 * (computeCurrentPhase) and FUN_14012e970 (startSession) in
 * accServer.exe.  Phase transitions are purely time-driven via
 * 6 scheduled timestamps populated when the first driver connects.
 */

#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* See lobby.c: _POSIX_C_SOURCE hides arc4random_uniform on glibc, OpenBSD,
 * and macOS even though libc has it, so declare it by hand.  glibc < 2.36
 * pulls the symbol from libbsd (-lbsd via the Makefile). */
uint32_t arc4random_uniform(uint32_t);

#include "bans.h"
#include "bcast.h"
#include "handshake.h"
#include "log.h"
#include "msg.h"
#include "penalty.h"
#include "prim.h"
#include "results.h"
#include "session.h"
#include "smpr.h"
#include "state.h"
#include "tick.h"
#include "weather.h"

/*
 * Formation / green-flag position gate range.  The exe builds a 27-entry
 * per-track table in FUN_14012c510 keyed by track name and copies the
 * matched track's formationStart / greenStart / greenEnd floats into the
 * SessionManager (FUN_140011150, FUN_14002aca0).  accd reproduces that
 * table in state.c track_zones[] and selects per track via
 * track_zones_apply().  The 0.80 / 0.89 / 0.96 triple is only the
 * not-found fallback (server_init), and event.json keys of the same names
 * still override per session.
 */
#define FORMATION_PRE_GREEN_EPS	0.05f

static int
wrapped_range_contains(float pos, float start, float end)
{
	/*
	 * FUN_1401342d0: test whether pos is inside a [start, end)
	 * half-open segment on the 0..1 normalized track loop,
	 * handling the start/finish line wrap (end <= start means
	 * the range crosses position 0).  Exe rotates one bound by
	 * +/-1.0 based on which side of 0.5 pos sits, then tests
	 * (start <= pos) && (pos < end) — half-open at the upper
	 * bound.  We had it inclusive on both ends.
	 */
	if (end <= start) {
		if (pos < 0.5f)
			start -= 1.0f;
		else
			end += 1.0f;
	}
	return start <= pos && pos < end;
}

static float
randomize_green_trigger(const struct Server *s)
{
	/* FUN_14012ee60: pick a random point inside
	 * [green_trigger_start, green_trigger_end] with wrap handling. */
	float start = s->green_trigger_start;
	float end = s->green_trigger_end;
	float span;
	float p;

	if (start <= end) {
		span = end - start;
		p = (float)arc4random_uniform(1u << 24) / (float)(1u << 24);
		return start + p * span;
	}
	span = (end + 1.0f) - start;
	p = (float)arc4random_uniform(1u << 24) / (float)(1u << 24);
	p = start + p * span;
	if (p >= 1.0f)
		p -= 1.0f;
	return p;
}

/*
 * Auto-derive shortFormationLap from the session list.  Matches
 * exe FUN_140029eb0 line 261 which sets ServerState+0x230 = 1
 * unless at least one race session has duration_seconds > 0x99c
 * (= 2460, a strict compare).  41 minutes is exactly 2460 s, so a
 * race of exactly 41 minutes stays short and only a race longer than
 * 41 minutes flips the flag to 0 (standard formation).  duration is
 * whole minutes here, so duration_min > 41 is the exact equivalent.
 *
 * The JSON "shortFormationLap" key in settings.json lands on a
 * different struct (SettingsConfig+0x110 per FUN_140106300 line
 * 619-621) and is NOT used for the formation_start transform —
 * the transform reads only the auto-derived byte.  We keep
 * s->short_formation_lap loaded for parity but ignore it here.
 */
static uint8_t
auto_short_formation(const struct Server *s)
{
	int i;
	for (i = 0; i < s->session_count; i++) {
		const struct SessionDef *def = &s->sessions[i];
		if (def->session_type == 10 && def->duration_min > 41) {
			/*
			 * Exe FUN_140023700 overrides the long-race auto-derive
			 * to 1 (short) on public-MP servers, matching the check
			 * applied to forceEntryList / allowAutoDQ / dumpEntryList.
			 */
			if (s->register_to_lobby && !s->is_cp_server &&
			    !s->is_cp_inv_server)
				return 1;
			return 0;	/* long race on private server */
		}
	}
	return 1;	/* short formation */
}

/*
 * FUN_14012f640 transform.  When formation_lap_type is not 3 or 5
 * (i.e. anything other than the silent path), the exe shifts the
 * formation_start trigger earlier in the lap before storing it in
 * SessionManager+0x288.  The shift depends on the auto-derived
 * short-formation byte:
 *
 *   shortFormation == 0 (long): start -= 0.16, wrap at 0
 *   shortFormation != 0 AND start > 0.7: start -= 0.5
 *
 * Without this, brands_hatch (formation_start = 0.7299) on a
 * non-silent formation type fires the formation-end gate at 73 %
 * of the lap on our server while the windows server fires it at
 * 22-57 % depending on whether a 41+ min race is in the schedule.
 *
 * Exe call site: FUN_14002f710 line 148-150:
 *   if ((formation_lap_type - 3) & 0xfd) != 0
 *       fVar43 = FUN_14012f640(fVar43, ServerState+0x230);
 */
static float
effective_formation_start(const struct Server *s)
{
	float v = s->formation_trigger_start;

	if (s->formation_lap_type == 3 || s->formation_lap_type == 5)
		return v;	/* silent path — no transform */
	if (auto_short_formation(s) == 0) {
		v -= 0.16f;
		if (v < 0.0f)
			v += 1.0f;
		return v;
	}
	if (v > 0.7f)
		return v - 0.5f;
	return v;
}

uint8_t
session_cur_type(const struct Server *s)
{
	if (s->session.session_index >= s->session_count)
		return 0xff;
	return s->sessions[s->session.session_index].session_type;
}

int
session_is_race(const struct Server *s)
{
	return session_cur_type(s) == 10;
}

int
session_is_qualy(const struct Server *s)
{
	return session_cur_type(s) == 4;
}

/*
 * Seed value for the per-car first-split gate (exe car+0x204, the same
 * byte the green flag's formation-mid latch uses).  The exe bulk-sets it
 * for every car at each session transition (FUN_1400197b0 line 174,
 * FUN_14002aca0 line 742) and its car constructor starts the field
 * non-zero, so a sector split is normally counted.  It is held clear
 * only for a Race running formationLapType 0 with automatic formation
 * that has not yet passed the formation phase; with the shipped default
 * of 3, and in every Practice or Qualifying session, the byte is already
 * set.
 *
 * accd used to leave the flag clear in every session and let the first
 * 0x20 flip it, which discarded sector 1 of each car's first lap and
 * logged it as 0:0:0 (issue #24).  The exe's remaining "not manual
 * formation" term is omitted: formationLapType 0 is already the outer
 * gate, so the only window where it would differ is a private server
 * deliberately running type 0.
 */
uint8_t
session_first_split_seed(const struct Server *s, uint8_t session_index)
{
	if (session_index >= s->session_count)
		return 1;
	return (s->sessions[session_index].session_type == 10 &&
	    s->formation_lap_type == 0) ? 0 : 1;
}

/*
 * Give the connected (used=1) or departed (used=0) cars the next grid
 * numbers, from next up to last, in their qualifying order. Returns
 * the next free number.
 */
static int
grid_from_qualy(struct Server *s, int prior, int used, int next, int last)
{
	int p, i;

	for (p = 1; p <= ACC_MAX_CARS && next < last; p++) {
		for (i = 0; i < ACC_MAX_CARS; i++) {
			struct CarEntry *car = &s->cars[i];
			const struct CarRaceState *q = car->race_archive[prior];

			if (car->driver_count == 0 || !car->used != !used ||
			    q == NULL || q->position != p)
				continue;
			car->race.grid_position = (int16_t)next++;
			break;
		}
	}
	return next;
}

void
session_reset(struct Server *s, uint8_t session_index)
{
	int i;
	uint8_t first_split_seed;

	/*
	 * Clear the per-session results lap log so the next session's
	 * results.json laps[] starts empty.  results_write() for the
	 * finishing session always runs before session_advance() reaches
	 * here, so the log has already been consumed.
	 */
	results_laps_reset(s);
	/* A car that left before this has its results written. */
	s->session_reset_ms = mono_ms();

	if (session_index >= s->session_count) {
		s->session.phase = PHASE_RESULTS;
		s->session.session_index = session_index;
		s->session.phase_started_ms = mono_ms();
		s->session.ts_valid = 0;
		log_info("session: no more sessions, entering RESULTS");
		return;
	}

	/*
	 * A reset back to session 0 means the whole weekend is starting
	 * over (either operator /track or the empty-server auto-reset in
	 * session_tick).  Drop every car's race_archive so a later 0x56
	 * garage request doesn't serve laps from the previous weekend.
	 */
	if (session_index == 0)
		session_archive_clear(s);

	{
		uint8_t at = s->session.ambient_temp;
		uint8_t tt = s->session.track_temp;
		uint8_t *lb = s->session.leaderboard_cache;
		size_t lb_cap = s->session.leaderboard_cache_cap;

		memset(&s->session, 0, sizeof(s->session));
		s->session.ambient_temp = at;
		s->session.track_temp = tt;
		/*
		 * Preserve the leaderboard cache allocation across the
		 * session reset; the next emit's deep-compare must see
		 * an empty cache_len so it fires the first 0x36 of the
		 * new session even when the payload bytes happen to
		 * match the prior session's last frame.
		 */
		s->session.leaderboard_cache = lb;
		s->session.leaderboard_cache_cap = lb_cap;
		s->session.leaderboard_cache_len = 0;
	}
	s->session.session_index = session_index;
	s->session.phase = PHASE_WAITING;
	s->session.phase_started_ms = mono_ms();
	s->session.ts_valid = 0;
	s->session.weekend_time_s =
	    (uint32_t)s->sessions[session_index].date_minute * 60u +
	    (uint32_t)s->sessions[session_index].hour_of_day * 3600u;

	/*
	 * Run the weekend grip forecast forward to this session's start
	 * (FUN_14002e670 mirror): the joining client sees the exe's predicted
	 * track state, with rubber built up by simulated weekend traffic.
	 */
	weather_grip_forecast_session(s, &s->sessions[session_index]);

	first_split_seed = session_first_split_seed(s, session_index);
	for (i = 0; i < ACC_MAX_CARS; i++) {
		struct CarRaceState *r = &s->cars[i].race;
		/*
		 * Preserve on_track across the per-session memset.  It
		 * mirrors the most recent ACP_CAR_LOCATION_UPDATE
		 * (location == Track), which the client only re-sends
		 * when the location *changes* — so a driver who's
		 * already on the grid at session_start doesn't re-emit
		 * one, and zeroing on_track here would leave the new
		 * leader-pick gate (FUN_1400428d0 mirror in tick.c)
		 * permanently blocked.  The remaining race-state
		 * fields (laps, cuts, latches) all want the fresh
		 * zero, so memset stays.
		 */
		uint8_t saved_on_track = r->on_track;

		memset(r, 0, sizeof(*r));
		r->best_lap_ms = 0;
		r->last_lap_ms = 0;
		r->last_split_id = SPLIT_ID_NONE;
		r->position = (int16_t)(i + 1);
		r->grid_position = -1;
		r->on_track = saved_on_track;
		r->formation_lap_done = first_split_seed;
		car_runtime_reset_gate(&s->cars[i].rt);
		s->cars[i].rt.last_moved_ms = 0;
	}

	/*
	 * Race grid assignment (FUN_140032400 equivalent).  The exe
	 * builds the grid from the most recent qualifying session's
	 * finishing order.  entrylist defaultGridPosition is a fallback
	 * that Kunos only honors when no qualifying session precedes
	 * the race (mixing the two logs a warning).
	 */
	if (s->sessions[session_index].session_type == 10) {
		int k, prior = -1;

		for (k = (int)session_index - 1; k >= 0; k--) {
			if (s->sessions[k].session_type == 4) {
				prior = k;
				break;
			}
		}
		/*
		 * Clear stale grid slots first so the defaultGridPosition
		 * collision check (server_validate_default_grid) only sees
		 * slots assigned earlier in this pass, mirroring the exe's
		 * per-join scan instead of false-matching last session's grid.
		 */
		for (i = 0; i < ACC_MAX_CARS; i++)
			if (s->cars[i].driver_count > 0)
				s->cars[i].race.grid_position = -1;
		if (prior >= 0) {
			/*
			 * FUN_140032400 numbers the connected cars in
			 * qualifying order without gaps, then the ones with no
			 * qualifying result.  The exe knows only connected
			 * cars.  A departed car is numbered after them while
			 * the grid has room, so it keeps a slot for the reclaim
			 * in handshake_handle and a live car never lands past
			 * the grid.  One that gets none is given a slot there
			 * when it comes back.
			 */
			int next = grid_from_qualy(s, prior, 1, 0, ACC_MAX_CARS);

			for (i = 0; i < ACC_MAX_CARS; i++) {
				struct CarEntry *car = &s->cars[i];

				if (!car->used || car->race.grid_position >= 0)
					continue;
				car->race.grid_position = (int16_t)next++;
				log_info("Car %u had no grid position "
				    "assigned; fallback to %d",
				    (unsigned)car->car_id, next);
			}
			(void)grid_from_qualy(s, prior, 0, next,
			    server_grid_slots(s));
		} else {
			/*
			 * No qualifying: the exe uses defaultGridPosition,
			 * never the practice finish order.  The cars without
			 * one take the next free slot, in a second pass so a
			 * fallback car does not take a slot a later car is
			 * entitled to (server_find_grid_slot derives the next
			 * free slot from the grid assigned so far).
			 */
			for (i = 0; i < ACC_MAX_CARS; i++) {
				struct CarEntry *car = &s->cars[i];

				if (car->driver_count > 0 &&
				    car->default_grid_position >= 0)
					car->race.grid_position = (int16_t)
					    server_validate_default_grid(s, i,
					    car->default_grid_position);
			}
			for (i = 0; i < ACC_MAX_CARS; i++) {
				struct CarEntry *car = &s->cars[i];
				int slot;

				if (!car->used || car->race.grid_position >= 0)
					continue;
				if ((slot = server_find_grid_slot(s)) >= 0)
					car->race.grid_position = (int16_t)slot;
			}
		}
		for (i = 0; i < ACC_MAX_CARS; i++) {
			struct CarEntry *car = &s->cars[i];

			if (car->driver_count == 0)
				continue;
			log_info("grid: car %d -> %d (from session %d%s)",
			    i, (int)car->race.grid_position, prior,
			    car->used ? "" : ", zombie");
		}
		/*
		 * The start trigger selects the first eligible car in race
		 * order. Use the new grid before the first sector report.
		 */
		session_recompute_standings(s);
		/*
		 * Hand the finished grid to the clients now.  The exe emits
		 * 0x3f from the session-completed branch of its tick
		 * (FUN_14002f710:516, gated on the ending session type being
		 * Qualifying), so a client holds the race grid before the race
		 * session opens.  It needs it that early: AC2 reads the record
		 * order in startSession (140e674e0.c:381-392) to set each car's
		 * physics grid position and its double-file column, and any car
		 * missing from the list lands on position 10000.  accd used to
		 * defer the broadcast to the race PRE_SESSION transition, a
		 * full preRaceWaitingTimeSeconds after the client had already
		 * laid the grid out from the stale qualy pit slots.
		 * A weekend without qualifying sends nothing, same as the exe.
		 */
		if (prior >= 0)
			broadcast_grid(s);
	}

	{
		const char *sname = "PRACTICE";
		uint8_t st = s->sessions[session_index].session_type;
		if (st == 4) sname = "QUALIFYING";
		else if (st == 10) sname = "RACE";
		log_info("session %u: waiting for drivers (%s)",
		    (unsigned)session_index, sname);
	}
}

/*
 * Populate the 7 schedule timestamps when the first driver
 * connects.  Matches FUN_14012e970 (startSession) in the exe:
 *   ts[0] = now - 1
 *   ts[1] = ts[0] + pre_ms        (pre_race_waiting_s for race; 3 s for P/Q)
 *   ts[2] = ts[1]                 (non-race; race holds ts[2..6] until
 *                                  the position-triggered formation/green)
 *   ts[3] = ts[2]                 (non-race; race = green-cross time)
 *   ts[4] = ts[3] + durationMs
 *   ts[5] = ts[4] + overtimeMs    (sessionOverTimeSeconds, 120 default)
 *   ts[6] = ts[5] + postMs        (post_race_s / post_qualy_s seconds)
 */

/*
 * Configured post-session grace in milliseconds for the current
 * session.  Honors postRaceSeconds for race / postQualySeconds
 * for everything else; falls back to 5 s if unset.  Used wherever
 * we collapse ts[6] after the overtime hold releases — previously
 * a hardcoded 5 s ignored the operator's setting.
 */
static uint64_t
post_grace_ms(const struct Server *s)
{
	uint16_t cfg;

	if (session_is_race(s))
		cfg = s->post_race_s;
	else if (session_is_qualy(s))
		cfg = s->post_qualy_s;
	else
		return 0;	/* practice: exe gives 0 ms aftercare */
	return (uint64_t)cfg * 1000ull;
}

/*
 * End overtime now, however it ended: nobody left racing, every car
 * finished or the deadline passed. ts[5]=ts[6]=now makes compute_phase
 * return PHASE_ADVANCE at once and advance_at_ms defers session_advance
 * for the full post-session grace, mirroring the exe's server+0x14180
 * aftercare counter, which always starts when the session completes
 * (FUN_14002f710 phase 7, "Session over, waiting %d postRaceSeconds").
 */
static void
overtime_close(struct Server *s, uint64_t now)
{
	s->session.overtime_hold = 0;
	s->session.cars_in_overtime = 0;
	s->session.overtime_leader_armed = 0;
	s->session.ts[5] = now;
	s->session.ts[6] = now;
	s->session.advance_at_ms = now + post_grace_ms(s);
}

/*
 * The exe's weekend reset (FUN_14002aca0) writes the results of the
 * session it abandons when its connection list is empty, so a session
 * cut short because everyone left still leaves a file. SMPR monitors
 * do not count, the exe has none. Called before anything changes the
 * session state, so the file describes the session that ran.
 */
void
session_dump_abandoned(struct Server *s)
{
	int i;

	if (!s->dump_leaderboards || !s->session.ts_valid ||
	    s->session.results_written)
		return;
	for (i = 0; i < ACC_MAX_CARS; i++)
		if (s->conns[i] != NULL && !s->conns[i]->is_smpr)
			return;
	(void)results_write(s);
	s->session.results_written = 1;
}

void
session_start(struct Server *s)
{
	const struct SessionDef *def =
	    &s->sessions[s->session.session_index];
	uint64_t now = mono_ms();
	/*
	 * Pre-session ("SESSION START") countdown.  The exe's SessionDef
	 * builder (FUN_14011abb0) applies preRaceWaitingTimeSeconds to the
	 * race only (type 10) and hardcodes a fixed 3 s window for practice
	 * and qualifying.  Applying the full pre-race wait to P/Q produced a
	 * visible ~80 s countdown before qualifying that stock servers never
	 * show (issue #18).
	 */
	uint64_t pre_ms = def->session_type == 10
	    ? (uint64_t)s->pre_race_waiting_s * 1000ull
	    : 3000ull;
	uint64_t dur_ms = (uint64_t)def->duration_min * 60000ull;
	uint64_t ot_ms  = (uint64_t)s->session_overtime_s * 1000ull;
	uint64_t post_ms = def->session_type == 10
	    ? (uint64_t)s->post_race_s * 1000ull
	    : def->session_type == 4
	      ? (uint64_t)s->post_qualy_s * 1000ull
	      : 0ull;	/* practice: exe gives 0 ms aftercare */

	/*
	 * 7 schedule boundaries matching the exe's sub-objects
	 * at +0x70..+0x1c0.  For non-race (P/Q), ts[1]=ts[2]=ts[3]
	 * (no formation lap).  For race, ts[3]..ts[6] are held at
	 * UINT64_MAX and only set when the leader's normalized track
	 * position triggers the green flag (FUN_14012f4a0).  No time
	 * fallback — matches exe exactly; session_overtime_car_finished
	 * and skip-grace collapse ts[5]/ts[6] when the race ends.
	 */
	s->session.ts[0] = now - 1;
	s->session.ts[1] = s->session.ts[0] + pre_ms;
	s->session.ts[2] = s->session.ts[1];
	if (def->session_type == 10) {
		/*
		 * Race uses position-triggered stamps for the formation-
		 * cross and green-cross boundaries, matching the exe's
		 * FUN_14012f300.  Hold ts[2]..ts[6] at UINT64_MAX until
		 * those triggers fire so the client's phase compute
		 * holds at phase 3 (formation lap running) through phase
		 * 4 (grid countdown / doubleFile) the same way Kunos's
		 * clients do.
		 */
		s->session.ts[2] = UINT64_MAX;
		s->session.ts[3] = UINT64_MAX;
		s->session.ts[4] = UINT64_MAX;
		s->session.ts[5] = UINT64_MAX;
		s->session.ts[6] = UINT64_MAX;
		s->session.formation_ended = 0;
		s->session.green_fired = 0;
		s->session.green_trigger = randomize_green_trigger(s);
		log_info("session_start: race green trigger rolled at "
		    "pos=%.3f (range [%.3f, %.3f])",
		    (double)s->session.green_trigger,
		    (double)s->green_trigger_start,
		    (double)s->green_trigger_end);
		log_info("session_start: formation_lap_type=%u "
		    "shortFormation auto=%u (json=%u) "
		    "formation_start raw=%.4f effective=%.4f",
		    (unsigned)s->formation_lap_type,
		    (unsigned)auto_short_formation(s),
		    (unsigned)s->short_formation_lap,
		    (double)s->formation_trigger_start,
		    (double)effective_formation_start(s));
		/*
		 * Formation-lap mid latch (exe car+0x204) bulk-set to
		 * match FUN_1400197b0 at session-transition time: its
		 * else branch fires for every `formation_lap_type != 0`
		 * (i.e. default, short, manual, verbose) and sets fmp=1
		 * for all cars before the race begins.  FUN_1400431e0's
		 * 0.6-0.7 latch only matters for cars that weren't
		 * present at the transition — mid-race joiners get the
		 * ctor default fmp=0 and must drive through the band
		 * before FUN_1400428d0's gate admits them.
		 *
		 * Previously we only bulk-set for formation_lap_type==1
		 * (manual), which deadlocked solo type-3 races: the
		 * driver reaches the green-trigger position before
		 * crossing 0.6-0.7 on their way round, gate blocks
		 * green indefinitely.
		 */
		{
			uint8_t preset = (s->formation_lap_type != 0) ? 1 : 0;
			int i;

			for (i = 0; i < ACC_MAX_CARS; i++) {
				s->cars[i].race.formation_mid_passed = preset;
				/*
				 * Seed on_track for cars already on the grid.
				 * The green-flag leader gate (tick.c) requires
				 * on_track, but the client only sends a 0x32
				 * CAR_LOCATION_UPDATE on a location CHANGE — a
				 * car spawned already on the race grid never
				 * emits a Track transition, so on_track would
				 * stay 0, no leader is ever picked, and the
				 * green flag never fires (issue #16).  A car
				 * that later reports Pitlane via 0x32 still
				 * flips on_track=0 and is correctly skipped.
				 */
				if (s->cars[i].used)
					s->cars[i].race.on_track = 1;
			}
		}
	} else {
		s->session.ts[3] = s->session.ts[2];
		s->session.ts[4] = s->session.ts[3] + dur_ms;
		s->session.ts[5] = s->session.ts[4] + ot_ms;
		s->session.ts[6] = s->session.ts[5] + post_ms;
	}
	s->session.ts_valid = 1;

	s->session_start_ms = now;
	s->session.phase_started_ms = now;
	log_info("session_start: scheduled slots "
	    "pre=%llums dur=%llums ot=%llums post=%llums",
	    (unsigned long long)pre_ms, (unsigned long long)dur_ms,
	    (unsigned long long)ot_ms, (unsigned long long)post_ms);

	/*
	 * Open a per-session latency-dump CSV if writeLatencyFileDumps=1.
	 * Closed by server_free or the next session_start (rotating).
	 * One row per authenticated conn per keepalive tick is appended
	 * from tick_run; see the consumer comment there.
	 */
	if (s->latency_dump_fp != NULL) {
		fclose((FILE *)s->latency_dump_fp);
		s->latency_dump_fp = NULL;
	}
	if (s->write_latency_dumps) {
		char path[384];
		time_t t = time(NULL);
		struct tm tm;
		const char *stype = def->session_type == 4 ? "Q"
		    : def->session_type == 10 ? "R" : "P";

		localtime_r(&t, &tm);
		snprintf(path, sizeof(path),
		    "results/latency_%04d%02d%02d_%02d%02d%02d_%s.csv",
		    tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		    tm.tm_hour, tm.tm_min, tm.tm_sec, stype);
		s->latency_dump_fp = fopen(path, "w");
		if (s->latency_dump_fp != NULL) {
			fprintf((FILE *)s->latency_dump_fp,
			    "mono_ms,conn_id,steam_id,avg_rtt_ms,"
			    "clock_offset_ms\n");
			fflush((FILE *)s->latency_dump_fp);
			log_info("latency dump: writing to %s", path);
		} else {
			log_warn("latency dump: fopen %s failed", path);
		}
	}
}

/*
 * Pure function: compute phase from server_now and the 7
 * schedule timestamps.  Matches FUN_14012e810.
 *
 * ts[0]: lobby start
 * ts[1]: pre-session end
 * ts[2]: formation end (= ts[1] non-race)
 * ts[3]: formation lap end (= ts[2] non-race)
 * ts[4]: session end (active duration)
 * ts[5]: overtime end
 * ts[6]: aftercare end
 */
static uint8_t
compute_phase(const struct SessionState *ss, uint64_t now)
{
	if (!ss->ts_valid)
		return PHASE_WAITING;
	if (now < ss->ts[0])
		return PHASE_WAITING;
	if (now < ss->ts[1])
		return PHASE_FORMATION;
	if (now < ss->ts[2])
		return PHASE_PRE_SESSION;
	if (now < ss->ts[3])
		return PHASE_SESSION;	/* race: formation done, green not yet fired */
	if (now < ss->ts[4])
		return PHASE_SESSION;
	if (now < ss->ts[5])
		return PHASE_OVERTIME;
	/* Exe's flag_override_stop_at_5: hold overtime until all
	 * cars have finished their lap or the hold is released. */
	if (ss->overtime_hold)
		return PHASE_OVERTIME;
	if (now < ss->ts[6])
		return PHASE_COMPLETED;
	return PHASE_ADVANCE;
}


int
session_advance_race_triggers(struct Server *s, float leader_pos)
{
	struct SessionState *ss = &s->session;
	const struct SessionDef *def;
	uint64_t now, dur_ms, fire_delay_ms;
	float green_end;

	if (!ss->ts_valid || ss->session_index >= s->session_count)
		return 0;
	def = &s->sessions[ss->session_index];
	if (def->session_type != 10)
		return 0;
	if (ss->green_fired)
		return 0;

	now = mono_ms();
	if (now < ss->ts[1])
		return 0;	/* still in pre-race waiting countdown */

	if (!ss->formation_ended) {
		float fstart = effective_formation_start(s);
		float pre_green = s->green_trigger_start -
		    FORMATION_PRE_GREEN_EPS;

		if (pre_green < 0.0f)
			pre_green += 1.0f;
		/*
		 * Degenerate-track guard (issue #16, nurburgring_24h).  When the
		 * transformed formation-end zone no longer covers the grid spawn
		 * (raw formation_start), a car held on the grid sits just past
		 * the zone, can never satisfy the position gate, and formation_end
		 * never fires, so the AC2 client keeps the car locked forever.
		 * This hits only nurburgring_24h of the 27 shipped tracks:
		 * green_start - 0.05 (0.9433) falls just below formation_start
		 * (0.9434) with green_start high and unwrapped, so a transformed
		 * effective_formation_start (formationLapType other than 3/5)
		 * builds a normal zone the grid is past.  The stock exe deadlocks
		 * here too; accd deliberately diverges to stay robust by falling
		 * back to the untransformed formation_start, which inverts the
		 * zone to near-whole-lap so it covers the grid, exactly as
		 * formationLapType 3 already does.  Non-degenerate tracks (the
		 * transformed zone still covers the grid, e.g. spa where the
		 * green zone wraps past the S/F line) are unaffected.
		 */
		if (!wrapped_range_contains(s->formation_trigger_start, fstart,
		    pre_green))
			fstart = s->formation_trigger_start;
		if (wrapped_range_contains(leader_pos, fstart, pre_green)) {
			ss->formation_ended = 1;
			/*
			 * FUN_14012f300 stamps +0x178 = now + 1000ms on
			 * formation crossing; the exe's phase-compute
			 * advances to phase 4 (doubleFile / grid countdown)
			 * only once that deadline passes.  Mirror it on
			 * ts[2] so the client runs through phase 3 → 4
			 * instead of jumping straight past formation.
			 */
			ss->ts[2] = now + 1000;
			log_info("formation end: leader norm_pos=%.3f "
			    "range=[%.3f, %.3f] doubleFile_at=%llums",
			    (double)leader_pos, (double)fstart,
			    (double)pre_green,
			    (unsigned long long)ss->ts[2]);
		}
		return 0;
	}

	/*
	 * formationLapType dictates which green-flag variant the exe
	 * runs (server_tick_tail at FUN_14002f710 line 290):
	 *   3 / 5 -> FUN_14012f300 silent path: fire when leader
	 *            crosses the RANDOMISED trigger point (+0x294 rolled
	 *            at session_start), never broadcast.  Default for
	 *            public servers.
	 *   else  -> FUN_14012f4a0 verbose path: fire anywhere in the
	 *            static [green_start, green_end] range; broadcast
	 *            "Race start initialized" on fire.  Used on private
	 *            servers with manual formation (type 1).
	 */
	{
		int silent = (s->formation_lap_type == 3 ||
		    s->formation_lap_type == 5);
		float lo, hi;

		if (silent) {
			/*
			 * FUN_14012f300 fires when the leader is in
			 * [green_trigger, green_end + 0.2 * |green_end -
			 * green_start|] (with wrap).  With defaults
			 * 0.89..0.96 that's a 0.037-wide window past the
			 * rolled point.  Our prior 0.02 single-point
			 * window was narrower than the exe's and often
			 * missed the leader on the first lap when the
			 * position update fell outside the 2 %
			 * slot — green wouldn't fire until the next full
			 * lap.
			 */
			float span = s->green_trigger_end -
			    s->green_trigger_start;
			if (span < 0.0f)
				span = -span;
			lo = ss->green_trigger;
			hi = s->green_trigger_end + 0.2f * span;
			if (hi >= 1.0f)
				hi -= 1.0f;
			if (!wrapped_range_contains(leader_pos, lo, hi))
				return 0;
		} else {
			lo = s->green_trigger_start;
			hi = s->green_trigger_end;
			if (!wrapped_range_contains(leader_pos, lo, hi))
				return 0;
		}

		green_end = silent ? ss->green_trigger : hi;
		ss->green_fired = 1;
		/*
		 * Start each driver's stint at the green flag.  The exe begins
		 * per-driver stint timing at driver take-control (connection
		 * handshake FUN_140025690:1015), which for a grid driver is
		 * before green; the green crossing is accd's race-scoped
		 * approximation so the grid->first-pit stint is counted toward
		 * the ExceededDriverStintLimit DQ (the exe runs the stint
		 * continuously through pit stops, so we no longer pause on pit
		 * location and no longer start on pit-exit).  Mid-race joiners
		 * are started at handshake.  stint_start_tracking's
		 * stint_start_ms!=0 guard keeps this idempotent; session_start's
		 * per-car memset already cleared stint_start_ms.
		 */
		{
			int sc;
			for (sc = 0; sc < ACC_MAX_CARS; sc++)
				if (s->cars[sc].used &&
				    s->cars[sc].driver_count > 0)
					stint_start_tracking(s, sc);
		}
		dur_ms = (uint64_t)def->duration_min * 60000ull;
		/*
		 * Phase 4 (= pre-race with grid lights) lasts from the
		 * green-position crossing until `now >= ts[3]`.  The exe
		 * stamps the deadline differently per path:
		 *
		 *   silent  (FUN_14012f300, formation_lap_type 3/5):
		 *           +0x1b0 = now + 1000 ms.  No red-lights
		 *           countdown — the 1 s grace just lets the 0x28
		 *           broadcast reach clients before the phase flip.
		 *
		 *   verbose (FUN_14012f4a0, formation_lap_type anything
		 *           else): +0x1b0 = now + rand_float * 0.07629628
		 *           + 3000 = uniform [3000, 5500] ms.  This 3–5.5
		 *           s window IS the client-side red-lights
		 *           countdown (no dedicated opcode; the client
		 *           renders 5 lights into the remaining time to
		 *           ts[3]).  A shorter window here makes the
		 *           HUD lights never appear.
		 */
		if (silent) {
			fire_delay_ms = 1000;
		} else {
			fire_delay_ms = 3000 +
			    (uint64_t)arc4random_uniform(2501);
		}
		ss->ts[3] = now + fire_delay_ms;
		ss->ts[4] = ss->ts[3] + dur_ms;
		ss->ts[5] = ss->ts[4] +
		    (uint64_t)s->session_overtime_s * 1000ull;
		/*
		 * Aftercare end: ts[6] must be a real time so
		 * compute_phase can transition PHASE_COMPLETED ->
		 * PHASE_ADVANCE and the session manager can wrap to
		 * the next weekend.  Without this ts[6] stays at the
		 * UINT64_MAX initial set by session_start (race branch),
		 * and a race that reaches PHASE_COMPLETED hangs there
		 * forever — session_advance never fires, the leaderboard
		 * never resets to session 0, and tail-cadence parity with
		 * kunos is broken.
		 */
		ss->ts[6] = ss->ts[5] +
		    (uint64_t)s->post_race_s * 1000ull;
		log_info("green flag (%s): leader norm_pos=%.3f trigger=%.3f "
		    "active_dur=%llums fire_in=%llums",
		    silent ? "silent" : "verbose",
		    (double)leader_pos, (double)green_end,
		    (unsigned long long)dur_ms,
		    (unsigned long long)fire_delay_ms);
		return silent ? 0 : 1;
	}
}

int
session_is_practice_or_qualy(const struct Server *s)
{
	uint8_t sidx = s->session.session_index;
	uint8_t st;

	if (sidx >= s->session_count)
		return 0;
	st = s->sessions[sidx].session_type;
	return st == 0 || st == 4;	/* P=0, Q=4 */
}

static int
cmp_cars(const struct Server *s, const struct CarEntry *a,
    const struct CarEntry *b)
{
	const struct CarRaceState *ra = &a->race;
	const struct CarRaceState *rb = &b->race;

	/*
	 * DQ'd cars always sort last regardless of lap count.
	 * Mirrors the first key of both FUN_140120970 (race) and
	 * FUN_140120c90 (qualy/practice): FUN_140117300 bitmask check on
	 * the active penalty wire code.  accd's disqualified flag is set
	 * by penalty_enqueue when exe_kind == EXE_DQ, which is the same
	 * condition the exe's bitmask tests for.
	 */
	if (ra->disqualified != rb->disqualified)
		return ra->disqualified ? 1 : -1;

	/*
	 * Retired cars sort after active cars, for both race and P/Q.
	 * Mirrors key 2 in both FUN_140120970 (race) and FUN_140120c90
	 * (qualy/practice): bit 6 (0x40) of the per-car race flags byte, applied
	 * before any timing key.
	 */
	{
		int ret_a = (ra->car_field & 0x40) != 0;
		int ret_b = (rb->car_field & 0x40) != 0;
		if (ret_a != ret_b)
			return ret_a ? 1 : -1;
	}

	if (session_is_practice_or_qualy(s)) {
		int32_t la = ra->best_lap_ms;
		int32_t lb = rb->best_lap_ms;

		if (la == 0 && lb == 0)
			return 0;
		if (la == 0)
			return 1;
		if (lb == 0)
			return -1;
		if (la != lb)
			return la < lb ? -1 : 1;
		/* Exe qualy comparator FUN_140120c90 tiebreaks by
		 * session-time-of-best: the lap set earlier ranks higher.
		 * (FUN_140120970 is the race comparator.) */
		if (ra->best_lap_set_at_ms != rb->best_lap_set_at_ms)
			return ra->best_lap_set_at_ms < rb->best_lap_set_at_ms
			    ? -1 : 1;
		return 0;
	}
	/*
	 * Mirror FUN_140127850 Key3: count all S/F crossings except the
	 * formation out-lap.  Kunos counts entries in the closed-lap vector
	 * where lap_time != 0x7fffffff, and the closed-lap vector stores
	 * the wire lap_time at +0x28 (never 0x7fffffff for real values);
	 * the INT32_MAX sentinel lives in the best-splits vector, not here.
	 * Cut laps and pit-exit out-laps are therefore counted in the sort
	 * key — a driver who cuts a lap does not drop behind someone with
	 * the same number of S/F crossings.  Formation out-laps ARE pushed
	 * in kunos (addSplit creates an open lap on the first sector), so
	 * kunos key3 = accd lap_count + 1 for every car simultaneously;
	 * the constant +1 offset preserves relative sort order.
	 * lap_history_count (valid-only) is intentionally NOT used here;
	 * it drives the 0x36 l2 lap-time list, not the position key.
	 */
	if (ra->lap_count != rb->lap_count)
		return (int)rb->lap_count - (int)ra->lap_count;
	/*
	 * During a running race, compare progress at the most recent timing
	 * line before falling back to the previous S/F crossing. Without
	 * this a car ahead at sector 2 stays behind until it completes a lap.
	 * Only 1 and 2 describe in-lap progress; 0 is S/F and the unset
	 * sentinel must not sort ahead of cars that actually posted a split.
	 * Keep formation and final classification on their existing keys.
	 * This is FUN_140120970 KEY[3], the split count of the open lap from
	 * FUN_140127850, then the KEY[5] time, which FUN_140126450 sets to
	 * the latest split crossing while a lap is open.
	 */
	if (s->session.green_fired && !s->session.results_written &&
	    s->session.phase >= PHASE_SESSION &&
	    s->session.phase <= PHASE_OVERTIME) {
		int sa = ra->last_split_id <= 2 ? ra->last_split_id : 0;
		int sb = rb->last_split_id <= 2 ? rb->last_split_id : 0;

		/* Cooldown splits cannot move a car ahead of a finisher on
		 * equal laps. Finished cars keep their finish-line ordering. */
		if (ra->finished != rb->finished)
			return ra->finished ? -1 : 1;
		if (!ra->finished) {
			int32_t ta = ra->last_split_ms > 0
			    ? ra->last_split_ms : INT32_MAX;
			int32_t tb = rb->last_split_ms > 0
			    ? rb->last_split_ms : INT32_MAX;

			if (sa != sb)
				return sa > sb ? -1 : 1;
			/* Unknown crossing times sort last within a sector,
			 * keeping this key transitive across three or more cars. */
			if (sa > 0 && ta != tb)
				return ta < tb ? -1 : 1;
		}
	}
	/*
	 * Mirrors FUN_140120970 KEY[5]: session-clock at last S/F crossing.
	 * The exe race sort folds unserved TP into this tiebreak; accd
	 * deliberately does not - penalties carry no live sort weight and are
	 * converted to TP at race end. The qualy comparator is FUN_140120c90.
	 *
	 * The lap counts are equal here. A formation crossing can set
	 * race_time_ms before green. Until both cars complete a racing lap,
	 * do not put a car with no crossing ahead of one that reported it.
	 */
	if (ra->lap_count > 0 && ra->race_time_ms != rb->race_time_ms)
		return ra->race_time_ms < rb->race_time_ms ? -1 : 1;
	/*
	 * Fall back to grid_position so the pole sitter leads the formation
	 * lap and the green-flag trigger picks position==1 correctly.
	 */
	if (ra->grid_position != rb->grid_position) {
		int16_t pa = ra->grid_position >= 0
		    ? ra->grid_position : INT16_MAX;
		int16_t pb = rb->grid_position >= 0
		    ? rb->grid_position : INT16_MAX;
		return pa < pb ? -1 : (pa > pb ? 1 : 0);
	}
	return 0;
}

/*
 * Rank every car in the standings, a departed car with a lap included,
 * as the exe ranks its whole timing vector whether a car is connected
 * or not. Leaving departed cars out kept their last position, which
 * then collided with the position of a connected car. A car outside
 * the standings has no position.
 */
void
session_recompute_standings(struct Server *s)
{
	int order[ACC_MAX_CARS];
	int n = 0, i, j;

	for (i = 0; i < ACC_MAX_CARS; i++) {
		if (car_in_standings(&s->cars[i]))
			order[n++] = i;
		else
			s->cars[i].race.position = 0;
	}
	for (i = 1; i < n; i++) {
		int key = order[i];
		j = i - 1;
		while (j >= 0 && cmp_cars(s, &s->cars[key],
		    &s->cars[order[j]]) < 0) {
			order[j + 1] = order[j];
			j--;
		}
		order[j + 1] = key;
	}
	for (i = 0; i < n; i++) {
		int idx = order[i];

		s->cars[idx].race.position = (int16_t)(i + 1);
	}
}

uint64_t
session_green_ms(const struct Server *s)
{
	if (s->session.ts_valid && s->session.ts[3] != UINT64_MAX)
		return s->session.ts[3];
	return s->session_start_ms;
}

const char *
session_phase_name(uint8_t p)
{
	switch (p) {
	case PHASE_WAITING:	return "WAITING";
	case PHASE_FORMATION:	return "FORMATION";
	case PHASE_PRE_SESSION:	return "PRE_SESSION";
	case PHASE_SESSION:	return "SESSION";
	case PHASE_OVERTIME:	return "OVERTIME";
	case PHASE_COMPLETED:	return "COMPLETED";
	case PHASE_ADVANCE:	return "ADVANCE";
	case PHASE_RESULTS:	return "RESULTS";
	default:		return "?";
	}
}

/*
 * Kunos-format phase name for the stdout `Detected sessionPhase` log
 * line.  Strings map by state-equivalence to the exe's computeCurrentPhase
 * (FUN_14012e810) level -> name table (FUN_140031e50): level 1 "waiting
 * for drivers", 2 "pre session", 3 "formation", 5 "session", 6 "session
 * overtime", 7 "session completed".  accd's FORMATION is the pre-race
 * countdown (exe level 2 "pre session") and PRE_SESSION is the formation
 * lap (exe level 3 "formation"), so the two read swapped relative to a
 * naive name.  Lowercase with spaces, no underscores; accweb's
 * `[A-Za-z ]+` regex accepts them.
 */
const char *
session_phase_kname(uint8_t p)
{
	switch (p) {
	case PHASE_WAITING:	return "waiting for drivers";
	case PHASE_FORMATION:	return "pre session";
	case PHASE_PRE_SESSION:	return "formation";
	case PHASE_SESSION:	return "session";
	case PHASE_OVERTIME:	return "session overtime";
	case PHASE_COMPLETED:	return "session completed";
	case PHASE_ADVANCE:	return "post session";
	case PHASE_RESULTS:	return "result ui";
	default:		return "unknown";
	}
}

/*
 * Kunos-format session-type name for the same stdout lines.
 * The wire enum is 0=Practice, 4=Qualifying, 10=Race.
 */
const char *
session_type_kname(uint8_t t)
{
	switch (t) {
	case 0:	return "Practice";
	case 4:	return "Qualifying";
	case 10:return "Race";
	default:return "Unknown";
	}
}

static void
enter_phase(struct Server *s, uint8_t new_phase)
{
	if (s->session.phase == new_phase)
		return;
	log_info("session %u: %s -> %s",
	    (unsigned)s->session.session_index,
	    session_phase_name(s->session.phase),
	    session_phase_name(new_phase));
	/* accweb regex: ^Detected sessionPhase <X> -> <Y> (Z)$ */
	{
		uint8_t st = (s->session.session_index < s->session_count)
		    ? s->sessions[s->session.session_index].session_type
		    : 0;
		log_kunos("Detected sessionPhase <%s> -> <%s> (%s)",
		    session_phase_kname(s->session.phase),
		    session_phase_kname(new_phase),
		    session_type_kname(st));
	}
	s->session.phase = new_phase;
	s->session.phase_started_ms = mono_ms();
	lobby_notify_session_changed(&s->lobby);
	/*
	 * Kunos emits 0x36 on phase boundaries that change the
	 * leaderboard record's cvar8 / phase-driven tail bytes (Q->R
	 * grid seeding, race COMPLETED tail, weekend ADVANCE).  Flag
	 * the leaderboard dirty for these transitions; the next tick
	 * drains the pending bit and runs the gated broadcast.  Phases
	 * that don't change leaderboard bytes (WAITING, FORMATION,
	 * OVERTIME mid-stretch) skip the trigger to avoid spurious
	 * emits.
	 */
	switch (new_phase) {
	case PHASE_PRE_SESSION:
	case PHASE_SESSION:
	case PHASE_COMPLETED:
	case PHASE_ADVANCE:
		leaderboard_request_emit(s);
		break;
	default:
		break;
	}
	/*
	 * Race-start grid dump: on the green-flag entry to PHASE_SESSION
	 * for a race session, log every used slot in pole-first order
	 * using the same `  Car N Pos M` shape we already emit at
	 * handshake.  This answers "who's on pole" from server output
	 * without needing the client UI, and any logparser (accweb's
	 * handleGridPosition is one) keeps its grid view in sync.
	 *
	 * **accd-only / not in kunos** — added by user request 2026-05-14
	 * (commit f821f80).  Kunos's accServer.exe never emits a
	 * `Race grid:` header; operators of stock kunos have to read
	 * the welcome trailer's spawnDef pcap to derive grid order.
	 * Don't delete this on a "match kunos byte-for-byte" cleanup;
	 * it's a deliberate UX addition, not a bug.
	 */
	if (new_phase == PHASE_SESSION &&
	    s->session.session_index < s->session_count &&
	    s->sessions[s->session.session_index].session_type == 10) {
		int pos, i;

		log_kunos("Race grid:");
		for (pos = 0; pos < ACC_MAX_CARS; pos++) {
			for (i = 0; i < ACC_MAX_CARS; i++) {
				if (s->cars[i].used &&
				    s->cars[i].race.grid_position == pos) {
					log_kunos("  Car %u Pos %d",
					    (unsigned)s->cars[i].car_id, pos);
				}
			}
		}
	}
}

void
session_tick(struct Server *s)
{
	uint64_t now;
	uint8_t new_phase;
	const struct SessionDef *def;

	if (s->session_count == 0)
		return;
	if (s->session.phase == PHASE_RESULTS)
		return;
	if (s->session.session_index >= s->session_count)
		return;

	def = &s->sessions[s->session.session_index];
	now = mono_ms();

	/*
	 * Start the session clock when the first driver connects.
	 * !ts_valid guard stops the double-call right after session_advance:
	 * session_advance itself calls session_start (ts_valid=1) but leaves
	 * phase at WAITING until the next compute_phase, so without this
	 * guard the next tick would re-call session_start and re-roll the
	 * race green trigger / nudge ts[0]/ts[1] by a few ms.  Matches the
	 * same guard in handshake.c:2035.
	 */
	if (s->session.phase == PHASE_WAITING &&
	    server_used_car_count(s) > 0 &&
	    !s->session.ts_valid) {
		session_start(s);
	}

	/*
	 * No drivers around: reset to the FIRST configured session
	 * (typically Practice) and go to WAITING.  This matches
	 * Kunos ("No drivers around, resetting session / Reset time
	 * to first session / sessionPhase <...> -> <waiting for
	 * drivers>").  Sends a 0xcb with phase=1 which keeps the
	 * public lobby listing as a joinable Practice server,
	 * instead of cycling through OVERTIME / COMPLETED where the
	 * server disappears from the public server list.
	 *
	 * Exe FUN_14002f710:679 gates on bVar8 != 1 (phase != WAITING):
	 * if the Race session is already waiting for drivers after Qualifying
	 * ended, stay there; only reset when active/completing with nobody.
	 */
	if (server_used_car_count(s) == 0 &&
	    s->session.phase != PHASE_WAITING) {
		log_info("no drivers, resetting to first session");
		session_dump_abandoned(s);
		session_reset(s, 0);
		lobby_notify_session_changed(&s->lobby);
		return;
	}

	/* Compute the new phase from schedule slots. */
	new_phase = compute_phase(&s->session, now);
	enter_phase(s, new_phase);

	/*
	 * Overtime entry check, applies to every session type: if no
	 * car is out of the pit/garage (in a race: with a lap done),
	 * waiting the overtime grace period serves no purpose. Collapse
	 * ts[5] so compute_phase jumps straight to COMPLETED on the next
	 * tick. Practice and qualifying need no completed lap, a car on
	 * its first flying lap keeps its right to finish; the snapshot
	 * below applies the exact FUN_140042890 test to those.
	 *
	 * For race sessions with cars still on track, activate the
	 * overtime hold so the schedule freezes until everyone has
	 * crossed the finish line.
	 */
	if (new_phase == PHASE_OVERTIME &&
	    s->session.overtime_hold == 0) {
		int i, racing = 0;
		for (i = 0; i < ACC_MAX_CARS; i++) {
			if (!s->cars[i].used)
				continue;
			if (s->cars[i].race.in_pit)
				continue;
			if (def->session_type == 10 &&
			    s->cars[i].race.lap_count == 0)
				continue;
			racing++;
		}
		if (racing == 0) {
			log_info("overtime: no car racing on track, "
			    "skipping grace period");
			overtime_close(s, now);
		} else if (def->session_type == 10) {
			s->session.overtime_hold = 1;
			s->session.cars_in_overtime = (int16_t)racing;
			/* Arm the leader-finish one-shot (SM+0x262). */
			s->session.overtime_leader_armed = 1;
			log_info("overtime: hold active, %d cars racing "
			    "(hard cap in %us)", racing,
			    (unsigned)s->session_overtime_s);
		} else if (def->session_type == 4 ||
		    def->session_type == 0) {
			/*
			 * Quali / Practice "Right to Finish": snapshot
			 * eligible cars at the moment the timer hits 0:00.
			 * A car is eligible if it is on track, not pitting,
			 * and has not yet cut this lap.  Eligibility is
			 * dropped when the car crosses S/F (session_quali_
			 * drop_eligibility). The per-tick scan below ends the
			 * hold once no unfinished car is still on track.
			 */
			const char *stype = def->session_type == 4
			    ? "quali" : "practice";
			int eligible = 0;
			for (i = 0; i < ACC_MAX_CARS; i++) {
				struct CarEntry *car = &s->cars[i];
				if (!car->used) {
					car->race.quali_eligible_to_finish = 0;
					continue;
				}
				/* Exe FUN_140042890 (param_2==0 path):
				 * eligible requires Track flag AND no
				 * HasCut (car+0x1e8 & 1 == 0) AND the
				 * car+0x1ec lap-progress counter <= 10000
				 * (the third conjunct, an unsigned-wrap test
				 * on the trailing 0x1e int16); a car already
				 * cut or past the counter cannot convert. */
				if (car->race.on_track &&
				    !car->race.in_pit &&
				    !(car->race.car_field & 0x0001) &&
				    car->rt.scalar_1ec <= 10000) {
					car->race.quali_eligible_to_finish = 1;
					eligible++;
				} else {
					car->race.quali_eligible_to_finish = 0;
				}
			}
			if (eligible > 0) {
				s->session.overtime_hold = 1;
				s->session.cars_in_overtime =
				    (int16_t)eligible;
				log_info("%s overtime: %d eligible cars "
				    "still on flying lap (hard cap in %us)",
				    stype, eligible,
				    (unsigned)s->session_overtime_s);
			} else {
				log_info("%s overtime: no eligible cars, "
				    "skipping grace", stype);
				overtime_close(s, now);
			}
		}
	}

	/*
	 * sessionOverTimeSeconds hard stop: close the session for everyone
	 * at the overtime deadline ts[5], regardless of how many cars are
	 * still on track. ts[5] is 0:00 plus sessionOverTimeSeconds, moved
	 * once to the leader's finish plus sessionOverTimeSeconds in a race
	 * (session_overtime_car_finished), as the exe does with SM+0x220.
	 * Without this a single AFK or crashed driver in OVERTIME holds the
	 * lobby forever.
	 */
	if (s->session.overtime_hold && now >= s->session.ts[5]) {
		log_info("overtime: deadline reached, %d cars still out, "
		    "releasing hold", (int)s->session.cars_in_overtime);
		overtime_close(s, now);
	}

	/*
	 * Release an active overtime hold when no car is still actively
	 * racing.
	 *
	 * Race sessions mirror exe FUN_14002f710 (phase==6 block) which
	 * calls FUN_140042890 per car: a non-finished car is considered
	 * still racing if (now - car+0x158 <= 300000 ms).  car+0x158 is
	 * last_moved_ms, updated on every 0x1e where |vec_c| > 5 km/h.
	 * When no non-finished car has moved in the last 300 s the hold
	 * releases.  Handles crashes, disconnects, and long pit stops
	 * without requiring a lap completion to decrement a counter.
	 *
	 * Practice and qualifying use the non-race test of the same
	 * function. In every session type a car that already finished
	 * (exe car+0x1d1 bit 0x04, any lap completed in overtime outside
	 * a race) no longer holds the session, even if it stays on track.
	 */
	if (s->session.overtime_hold) {
		int i, still_racing = 0;
		for (i = 0; i < ACC_MAX_CARS; i++) {
			struct CarEntry *car = &s->cars[i];
			if (!car->used || car->race.finished)
				continue;
			if (session_is_race(s)) {
				if (car->rt.last_moved_ms > 0 &&
				    now - car->rt.last_moved_ms <=
				    300000ull)
					still_racing++;
			} else {
				/* Exe FUN_140042890 (param_2==0, non-race):
				 * eligible iff on_track && !(car+0x1e8 & 1)
				 * && car+0x1ec <= 10000.  in_pit is redundant
				 * (in-pit cars have on_track=0). */
				if (car->race.on_track &&
				    !(car->race.car_field & 0x0001) &&
				    car->rt.scalar_1ec <= 10000)
					still_racing++;
			}
		}
		if (still_racing == 0) {
			log_info("overtime: no car still racing, "
			    "releasing hold");
			overtime_close(s, now);
		}
	}

	/*
	 * Drive the in-game clock from the moment WAITING ends through
	 * OVERTIME.  The exe (FUN_14011f460) advances on every tick except
	 * WAITING-with-no-drivers; formation lap and pre-session window
	 * count toward elapsed time.
	 */
	if (s->session.phase >= PHASE_FORMATION &&
	    s->session.phase <= PHASE_OVERTIME) {
		uint64_t active_start = s->session.ts[0];
		uint64_t elapsed = now > active_start
		    ? now - active_start : 0;
		s->session.weekend_time_s =
		    (uint32_t)(def->date_minute * 60 +
		    def->hour_of_day * 3600 +
		    elapsed / 1000 * def->time_multiplier);
	}

	/*
	 * Time remaining in the active session, in ms.  Used by the
	 * lobby session-update message and the admin console.
	 * Computed as ts[4] (active end) minus now, clamped to 0.
	 * ts[4] = UINT64_MAX is a "not yet known" sentinel set during
	 * race pre-green (session.c init for green-flag race); the
	 * subtraction would produce a huge value the i32 cast wraps,
	 * so report 0 in that window.  Also clamp values that exceed
	 * INT32_MAX (~24.8 days) for endurance-style sessions.
	 */
	if (s->session.ts_valid && s->session.ts[4] > now &&
	    s->session.ts[4] != UINT64_MAX) {
		uint64_t delta = s->session.ts[4] - now;
		s->session.time_remaining_ms = delta > INT32_MAX
		    ? INT32_MAX : (int32_t)delta;
	} else {
		s->session.time_remaining_ms = 0;
	}

	/*
	 * Phase 7 (ADVANCE) triggers session advance, but the caller
	 * (tick_run) drives it AFTER the one-shot transition block so the
	 * end-of-session results emit and the 0x28 ADVANCE phase are
	 * observed before the next session resets the state.
	 */
}

/*
 * Called from the lap handler when a race car finishes during
 * overtime. Only the leader matters here: the hold itself is
 * released by the per-tick scan in session_tick once no unfinished
 * car is still racing, as in the exe (FUN_14002f710 phase 6).
 * Counting finishers here instead let a car crossing the line twice
 * release the hold while others were still on track.
 */
void
session_overtime_car_finished(struct Server *s, int car_id)
{
	uint64_t now;

	if (!s->session.overtime_hold || !session_is_race(s))
		return;
	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;

	/*
	 * Leader-finish one-shot (SM+0x262, exe FUN_14012ed70): when the
	 * race leader crosses S/F during overtime, move the overtime
	 * deadline SM+0x220 (ts[5]) to now + sessionOverTimeSeconds so the
	 * rest of the field gets the full window from the leader's finish.
	 * It fires once, the arm flag is cleared. ts[6] follows ts[5] as
	 * in the schedule built by session_start.
	 */
	if (!s->session.overtime_leader_armed ||
	    s->cars[car_id].race.position != 1)
		return;
	now = mono_ms();
	s->session.overtime_leader_armed = 0;
	s->session.ts[5] = now +
	    (uint64_t)s->session_overtime_s * 1000ull;
	s->session.ts[6] = s->session.ts[5] + post_grace_ms(s);
	log_info("overtime: leader finished, deadline in %us",
	    (unsigned)s->session_overtime_s);
}

/*
 * Quali/Practice lap-finish: drop a car's right-to-finish during
 * overtime.  Called from the lap-completion path when an eligible
 * car crosses S/F.  No-op outside Quali/Practice overtime.  When
 * the eligibility set empties, releases the hold and lets the phase
 * advance.
 */
void
session_quali_drop_eligibility(struct Server *s, int car_id)
{
	struct CarRaceState *r;
	uint8_t stype;

	if (s->session.phase != PHASE_OVERTIME)
		return;
	if (s->session.session_index >= s->session_count)
		return;
	stype = s->sessions[s->session.session_index].session_type;
	if (stype != 4 && stype != 0)
		return;
	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	r = &s->cars[car_id].race;
	if (!r->quali_eligible_to_finish)
		return;
	r->quali_eligible_to_finish = 0;
	if (s->session.cars_in_overtime > 0)
		s->session.cars_in_overtime--;
	if (s->session.cars_in_overtime <= 0 &&
	    s->session.overtime_hold) {
		log_info("quali overtime: all eligible cars done, "
		    "releasing hold");
		overtime_close(s, mono_ms());
	} else {
		log_info("quali overtime: car %d dropped "
		    "(%d eligible left)", car_id,
		    (int)s->session.cars_in_overtime);
	}
}

/*
 * Push a 0x28 SRV_LARGE_STATE_RESPONSE to every authenticated conn
 * using the current session state.  Intended for the transient window
 * between session_reset (which clears ts_valid so every slot emits as
 * invalid) and session_start (which populates ts[] and sets ts_valid=1
 * again).  Kunos's reference capture shows a ~150 ms gap with one
 * all-INV 0x28 right at the sidx transition; emitting the same frame
 * signals the session-index change cleanly to the client so it can
 * reset its per-session state before the valid slot values come in.
 */
static void
broadcast_session_mgr_state_all(struct Server *s)
{
	int i;
	struct ByteBuf bb;
	uint64_t now_ms = mono_ms();

	bb_init(&bb);
	for (i = 0; i < ACC_MAX_CARS; i++) {
		struct Conn *c = s->conns[i];
		uint32_t client_ts_est;

		if (c == NULL || c->state != CONN_AUTH || c->is_smpr)
			continue;
		if (c->last_udp_server_ms != 0)
			client_ts_est = c->last_udp_client_ts +
			    ((uint32_t)now_ms - c->last_udp_server_ms);
		else
			client_ts_est = c->last_pong_client_ts;
		bb_clear(&bb);
		if (wr_u8(&bb, SRV_LARGE_STATE_RESPONSE) == 0 &&
		    write_session_mgr_state(&bb, s, client_ts_est,
			dbl_to_u32((double)c->best_rtt_ms +
			c->drift_ms)) == 0)
			(void)conn_send_framed(c, bb.data, bb.wpos);
	}
	bb_free(&bb);
}

void
session_advance(struct Server *s)
{
	uint8_t next = (uint8_t)(s->session.session_index + 1);

	if (!s->session.results_written) {
		/*
		 * Respect the dumpLeaderboards knob here too: the normal
		 * end-of-session path gates the write in tick.c, but admin
		 * /next force-advances call session_advance directly with
		 * results_written still clear, so without this gate /next
		 * would write results even when the operator disabled it.
		 */
		if (s->dump_leaderboards)
			(void)results_write(s);
		s->session.results_written = 1;
	}

	if (next >= s->session_count) {
		int ci;
		uint8_t empty_results[2] = { SRV_SESSION_RESULTS, 0 };

		/*
		 * Weekend complete: loop back to session 0 silently.
		 * Kunos does NOT emit 0x40 on the automatic wrap (81-min
		 * replay saw 8 × 0x3e session-results and 0 × 0x40).
		 * 0x40 is reserved for the admin /resetWeekend command,
		 * not the natural end-of-sessions rollover.
		 *
		 * Emit a trailing empty 0x3e (count=0) to clear the
		 * client-side session-results widget before the wrap.
		 * This is **accd-only** at this site: the wine-VM kunos
		 * capture is too flaky to confirm whether the real exe
		 * emits the same 2 B frame during natural wrap, so the
		 * run_race_end pcap diff treats this as a wine flake
		 * (see memory:feedback_wine_cpu_starvation_ring_evict).
		 * Either way the empty frame is a widget hint that makes
		 * the AC2 results panel collapse cleanly across the
		 * wrap; clients that don't see it just keep showing the
		 * previous-weekend frame until the next session's real
		 * results arrive.  Cost is 2 bytes per peer per wrap.
		 */
		for (ci = 0; ci < ACC_MAX_CARS; ci++) {
			struct Conn *c = s->conns[ci];
			if (c == NULL || c->state != CONN_AUTH ||
			    c->is_smpr)
				continue;
			(void)conn_send_framed(c, empty_results,
			    sizeof(empty_results));
		}
		log_info("session: weekend complete, resetting to "
		    "session 0");
		/* accweb regex: ^Resetting race weekend$ */
		log_kunos("Resetting race weekend");
		/*
		 * Kicks are ephemeral and tied to the in-progress weekend;
		 * a fresh weekend gets a fresh kick list (kunos clears them
		 * on wrap too).  Bans persist across the wrap.
		 */
		bans_init(&s->kicks);
		session_reset(s, 0);
		/*
		 * Force-emit 0x36 after the wrap-to-session-0 reset.
		 * session_reset zeroes leaderboard_cache_len so the next
		 * gated emit would fire on the first byte difference, but
		 * kunos's pcap shows a 0x36 even when the fresh standings
		 * coincidentally match the prior frame (e.g. a 1-bot
		 * weekend wraps with identical row shape).  Force-emit
		 * here is belt-and-suspenders.
		 */
		(void)broadcast_leaderboard_force(s);
		/*
		 * Transient all-INV 0x28 between reset and start.  Matches
		 * the ~150 ms gap observed in Kunos's reference race-start
		 * capture; signals the session-index change to the client
		 * so it can clear per-session state before the valid slot
		 * timestamps come in.
		 */
		broadcast_session_mgr_state_all(s);
		smpr_broadcast_session_state(s);
		if (server_used_car_count(s) > 0)
			session_start(s);
		return;
	}
	{
		/*
		 * accweb regex: ^Session changed: X -> Y N$ where X and
		 * Y are session type names ("Practice", "Qualifying",
		 * "Race") and N is the new session index.
		 */
		uint8_t prev_t = (s->session.session_index < s->session_count)
		    ? s->sessions[s->session.session_index].session_type
		    : 0;
		uint8_t next_t = (next < s->session_count)
		    ? s->sessions[next].session_type : 0;
		log_kunos("Session changed: %s -> %s %u",
		    session_type_kname(prev_t),
		    session_type_kname(next_t),
		    (unsigned)next);
	}
	session_reset(s, next);
	/*
	 * Same belt-and-suspenders force-emit on the within-weekend
	 * session boundary (P->Q->R).  session_reset zeroed the cache;
	 * the new session's leaderboard may have identical byte shape
	 * (single bot, same race_number, same drivers[]) but kunos
	 * still emits.
	 */
	(void)broadcast_leaderboard_force(s);
	broadcast_session_mgr_state_all(s);
	smpr_broadcast_session_state(s);
	if (server_used_car_count(s) > 0)
		session_start(s);
}

/*
 * Force the current session to end and advance on the next tick — the
 * shared body of the /next admin command (chat + console).  Collapses
 * every schedule boundary from ts[1] on to now so compute_phase reaches
 * PHASE_ADVANCE even when the session has not started its active clock:
 * a race held in PHASE_PRE_SESSION keeps ts[2]/ts[3] at UINT64_MAX until
 * the green flag, so collapsing only ts[4..6] left /next a no-op on a
 * pre-green race (issue #17).  Mirrors the exe's FUN_14012e140, which
 * clamps every session-manager slot to now.  The tick's phase-transition
 * one-shot (results write + 0x3e broadcast + archive + ratings save) runs
 * first, then session_advance fires in the same tick (advance_at_ms == 0).
 *
 * With no schedule yet (no drivers) there is nothing to archive: advance
 * directly.
 */
void
session_advance_now(struct Server *s)
{
	if (s->session.ts_valid) {
		uint64_t now_ms = mono_ms();
		int k;

		s->session.overtime_hold = 0;
		s->session.overtime_leader_armed = 0;
		s->session.cars_in_overtime = 0;
		for (k = 1; k < 7; k++)
			if (s->session.ts[k] > now_ms)
				s->session.ts[k] = now_ms;
		s->session.advance_at_ms = 0;
	} else {
		session_advance(s);
	}
}

/*
 * Restart the current session in place — the shared body of the
 * /restart admin command (chat + console).  Unlike /next this does NOT
 * advance the session index and does NOT write results: it re-arms the
 * same session from scratch, mirroring the exe's /restart handler
 * (FUN_140021680:320-337 → FUN_14012ef20 rebuild phase descriptors +
 * FUN_14012af40 clear the per-car lap/results lists + FUN_14012e230
 * refresh the 0x28 snapshot), which never calls the advance function
 * FUN_14012e140.  session_reset re-arms the current index and clears
 * the per-car race state; the force emits + broadcasts match the
 * within-weekend boundary tail of session_advance so the client sees
 * the reset immediately.  With no schedule yet (no drivers) session_reset
 * leaves ts_valid=0 and the next tick auto-starts once a car is present.
 */
void
session_restart_current(struct Server *s)
{
	uint8_t cur = s->session.session_index;

	if (cur >= s->session_count) {
		session_advance(s);
		return;
	}
	session_reset(s, cur);
	(void)broadcast_leaderboard_force(s);
	broadcast_session_mgr_state_all(s);
	smpr_broadcast_session_state(s);
	if (server_used_car_count(s) > 0)
		session_start(s);
}

/*
 * Driver-stint tracker — matches FUN_14012ae10 on a per-car,
 * per-driver basis.  Accumulates on-track time into
 * driver_stint_ms[current_driver_index] and enqueues a DQ at
 * session end when any of the FUN_14012ae10 conditions fires:
 *   ExceededDriverStintLimit  (some driver's total > driverStintTime)
 *   DriverRanNoStint          (a registered driver has 0 ms)
 * The IgnoredDriverStint DT fires from h_mandatory_pitstop_served
 * (handlers.c) when isMandatoryPitstopSwapDriverRequired=1 and the
 * pit-entry driver is still active at pit-served time.  Repeated
 * misses step the DT → SG30 → DQ ladder inside penalty_enqueue
 * (penalty.c) — one visible Penalty per miss.
 */

void
stint_start_tracking(struct Server *s, int car_id)
{
	struct CarRaceState *r;

	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	r = &s->cars[car_id].race;
	if (r->stint_start_ms != 0)
		return;	/* already tracking */
	r->stint_start_ms = mono_ms();
}

void
stint_stop_tracking(struct Server *s, int car_id)
{
	struct CarRaceState *r;
	struct CarEntry *car;
	uint64_t now, delta;
	uint8_t d;

	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	car = &s->cars[car_id];
	r = &car->race;
	if (r->stint_start_ms == 0)
		return;	/* not tracking */
	now = mono_ms();
	delta = now - r->stint_start_ms;
	r->stint_start_ms = 0;

	d = car->current_driver_index;
	if (d < ACC_MAX_DRIVERS_PER_CAR) {
		int64_t total = (int64_t)r->driver_stint_ms[d] + (int64_t)delta;
		if (total > INT32_MAX)
			total = INT32_MAX;
		r->driver_stint_ms[d] = (int32_t)total;
	}
}

/*
 * Race-end checks for one car (FUN_14012ae10): mandatory pit, then
 * DriverRanNoStint, then ExceededDriverStintLimit.  Runs once per car
 * and session.  The short circuit is only set when the penalty was
 * actually applied, so a car the queue refused still gets its DT/SG
 * conversion.
 */
static void
race_end_check_car(struct Server *s, int i, int is_race)
{
	struct CarEntry *car = &s->cars[i];
	struct CarRaceState *r = &car->race;
	int d;

	if (r->race_end_checked)
		return;
	r->race_end_checked = 1;
	/* Flush any in-progress stint before checking. */
	stint_stop_tracking(s, i);
	if (r->disqualified)
		return;	/* already DQ'd, skip */

	/*
	 * Mandatory-pitstop violation (FUN_14012ae10 first DQ
	 * branch, Disqualified_IgnoredMandatoryPit, category 6).
	 * Only runs in race sessions where the car actually raced.
	 */
	if (is_race && s->mandatory_pit_count > 0 &&
	    r->lap_count > 0 &&
	    r->mandatory_pit_served < s->mandatory_pit_count) {
		log_info("Car %d ignored mandatory pit (need %u, "
		    "served %u) -> DQ", i,
		    (unsigned)s->mandatory_pit_count,
		    (unsigned)r->mandatory_pit_served);
		/*
		 * force=0 so penalty_enqueue's cat6 rewrite fires:
		 * the exe (FUN_14012ae10 -> FUN_140125f50:141) turns a
		 * non-forced IgnoredMandatoryPit DQ into a 130 s post-
		 * race time penalty, NOT an outright DQ.  value=0 and
		 * category 6 match the exe call; the rewrite overrides
		 * both to 130 / cat 8.  One session-end violation per
		 * car, so stop here.
		 */
		if (penalty_enqueue(s, i, EXE_DQ, 6, 0, 0, 0,
		    REASON_IGNORED_MANDATORY_PIT) >= 0)
			r->race_end_short_circuit = 1;
		return;
	}

	/*
	 * Driver-ran-no-stint violation (FUN_14012ae10 second DQ
	 * branch, Disqualified_DriverRanNoStint, category 13): a
	 * multi-driver car where at least one registered driver
	 * never took a turn.  Gated on a configured driver-stint
	 * limit, same as the stint-limit check below; single-driver
	 * entries are exempt.
	 */
	if (is_race && s->driver_stint_time_s != 0 &&
	    car->driver_count > 1 && r->lap_count > 0) {
		int skipped = -1;

		for (d = 0; d < car->driver_count &&
		    d < ACC_MAX_DRIVERS_PER_CAR; d++) {
			if (r->driver_stint_ms[d] == 0) {
				skipped = d;
				break;
			}
		}
		if (skipped >= 0) {
			log_info("Car %d driver %d never took a "
			    "stint -> DQ", i, skipped);
			/*
			 * kunos materializes this as category 13
			 * (DriverRanNoStint) but FUN_1400f03b0 has no
			 * cat-13 DQ entry, so the 0x36 tail byte is 0.
			 * accd's reason enum is crossed against the
			 * kunos category labels (see handlers.c 0x41
			 * map): REASON_EXCEEDED_DRIVER_STINT_LIMIT is
			 * the one whose PEN_DQ wire value is 0, so it
			 * is the correct reason here.  Category stays
			 * 13 for the results.json label.
			 */
			if (penalty_enqueue(s, i, EXE_DQ, 13, 0, 1,
			    0, REASON_EXCEEDED_DRIVER_STINT_LIMIT) >= 0)
				r->race_end_short_circuit = 1;
			return;
		}
	}

	/*
	 * Per-driver stint-time violation (FUN_14012ae10 third DQ
	 * branch, ExceededDriverStintLimit, category 12).  Only runs
	 * when the driver-stint limit is configured.
	 */
	if (s->driver_stint_time_s != 0) {
		int violated = 0;
		uint32_t limit_s = s->driver_stint_time_s;

		for (d = 0; d < car->driver_count &&
		    d < ACC_MAX_DRIVERS_PER_CAR; d++) {
			uint32_t stint_s = (uint32_t)(
			    r->driver_stint_ms[d] / 1000);
			/*
			 * Compare in ms like the exe (FUN_14012ae10:
			 * limit_s*1000 < stint_ms); truncating to whole
			 * seconds first would grant up to ~999 ms of
			 * leniency at the boundary.
			 */
			if ((int64_t)r->driver_stint_ms[d] >
			    (int64_t)limit_s * 1000) {
				log_info("Car %d driver %d stint "
				    "%us > limit %us -> DQ", i, d,
				    (unsigned)stint_s,
				    (unsigned)limit_s);
				violated = 1;
				break;
			}
		}
		if (violated) {
			/*
			 * kunos materializes this as category 12
			 * (ExceededDriverStintLimit); FUN_1400f03b0
			 * cat-12 DQ -> wire 0x1c (28).  accd's crossed
			 * reason enum yields 28 for PEN_DQ under
			 * REASON_DRIVER_RAN_NO_STINT, so that is the
			 * correct reason here.  Category stays 12 for
			 * the results.json label.
			 */
			if (penalty_enqueue(s, i, EXE_DQ, 12, 0,
			    1, 0,
			    REASON_DRIVER_RAN_NO_STINT) >= 0)
				r->race_end_short_circuit = 1;
			return;	/* already DQ'd */
		}
	}
}

/*
 * The exe (FUN_14012b380) runs the race-end checks as a car crosses
 * S/F in PHASE_OVERTIME or later, while it is still connected.  Called
 * from the lap handler when that crossing finishes the car, so a
 * driver who leaves after the flag cannot skip them.
 */
void
session_race_end_check_car(struct Server *s, int car_id)
{
	struct CarEntry *car;

	if (car_id < 0 || car_id >= ACC_MAX_CARS)
		return;
	car = &s->cars[car_id];
	if (car->driver_count == 0 || car->race.lap_count == 0)
		return;
	race_end_check_car(s, car_id, session_is_race(s));
}

void
stint_check_violations(struct Server *s)
{
	int i;
	int is_race = session_is_race(s);
	uint32_t leader_laps = 0;

	/*
	 * Find the leader lap count.  Used below to catch cars that
	 * completed the race before PHASE_OVERTIME started (e.g. the
	 * leader in a fixed-lap race whose final S/F crossing happened
	 * in PHASE_SESSION, before r->finished was set).
	 */
	for (i = 0; i < ACC_MAX_CARS; i++) {
		const struct CarEntry *ce = &s->cars[i];
		if (ce->driver_count > 0 &&
		    (uint32_t)ce->race.lap_count > leader_laps)
			leader_laps = (uint32_t)ce->race.lap_count;
	}

	/*
	 * Each per-check gate handles its own "not configured" case.
	 * The exe (FUN_14012ae10) checks the mandatory pit first, then
	 * DriverRanNoStint, then ExceededDriverStintLimit, and gates both
	 * stint checks on a configured driver-stint limit.  Mirror that
	 * order and gating (the config cascade keeps driver_stint_time_s
	 * non-zero for any race with a duration).
	 */

	for (i = 0; i < ACC_MAX_CARS; i++) {
		struct CarEntry *car = &s->cars[i];

		if (car->driver_count == 0 || car->race.lap_count == 0)
			continue;
		/*
		 * Exe (FUN_14012b380) triggers FUN_14012ae10 only when a
		 * car crosses S/F during PHASE_OVERTIME or later.  Cars
		 * that disconnected before overtime started and never
		 * crossed S/F in overtime (r->finished == 0 AND lap_count
		 * < leader_laps) must not be checked here.  Cars with
		 * r->finished set crossed S/F in overtime; cars whose
		 * lap_count matches the leader completed the race even if
		 * their final S/F crossing happened before PHASE_OVERTIME.
		 */
		if (!car->race.finished &&
		    (uint32_t)car->race.lap_count < leader_laps)
			continue;
		race_end_check_car(s, i, is_race);
	}
}

/*
 * Take a snapshot of every used car's CarRaceState and store it
 * in the corresponding race_archive[] slot so future 0x56
 * ACP_LOAD_SETUP requests can serve laps from this session after
 * we've moved on to the next one.  A stale slot (should not
 * normally happen but defensive) is freed first.
 */
void
session_archive_snapshot(struct Server *s)
{
	uint8_t idx = s->session.session_index;
	int j;

	if (idx >= ACC_MAX_SESSIONS)
		return;
	for (j = 0; j < ACC_MAX_CARS; j++) {
		struct CarEntry *car = &s->cars[j];
		struct CarRaceState *snap;

		if (!car->used && car->race.lap_count == 0)
			continue;
		if (car->race_archive[idx] != NULL) {
			free(car->race_archive[idx]);
			car->race_archive[idx] = NULL;
		}
		snap = malloc(sizeof(*snap));
		if (snap == NULL) {
			log_warn("session_archive_snapshot: oom for car %d "
			    "session %u", j, (unsigned)idx);
			continue;
		}
		*snap = car->race;
		car->race_archive[idx] = snap;
	}
	log_info("session_archive_snapshot: session %u archived",
	    (unsigned)idx);
}

void
session_archive_clear(struct Server *s)
{
	int j, k;

	for (j = 0; j < ACC_MAX_CARS; j++) {
		struct CarEntry *car = &s->cars[j];
		for (k = 0; k < ACC_MAX_SESSIONS; k++) {
			if (car->race_archive[k] != NULL) {
				free(car->race_archive[k]);
				car->race_archive[k] = NULL;
			}
		}
	}
}
