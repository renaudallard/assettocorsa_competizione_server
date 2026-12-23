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
 * handshake.h -- ACP_REQUEST_CONNECTION (0x09) parser and
 * 0x0b handshake response builder.
 */

#ifndef ACCD_HANDSHAKE_H
#define ACCD_HANDSHAKE_H

#include <stddef.h>

#include "state.h"

/*
 * Parse and act on an ACP_REQUEST_CONNECTION message body
 * (msg id byte already consumed).  Validates the version,
 * password, server-full state, and entry list.  Calls
 * handshake_send_response() with the appropriate accept or
 * reject outcome and updates the connection state.
 *
 * Returns 0 on success (whether accepted or rejected — both
 * are "successfully handled"), -1 on a fatal protocol error
 * that should drop the connection.
 */
int	handshake_handle(struct Server *s, struct Conn *c,
		const unsigned char *body, size_t len);

/*
 * Build the welcome trailer body (carIndex + trackName + eventId +
 * session list + entry list + per-car records).  Used by both the
 * 0x0b handshake response and the 0x4b welcome redelivery.
 */
int	build_welcome_trailer(struct ByteBuf *bb, struct Server *s,
		struct Conn *c);

/*
 * Emit one spawnDef record for the car at `car_slot`.  Used by
 * the welcome trailer spawnDef loop and by the 0x23 CarInfoResponse
 * reply.  Returns -1 if the car is not connected or lacks a valid
 * handshake echo.
 */
int	write_spawn_def(struct ByteBuf *bb, struct Server *s, int car_slot);

/*
 * Emit the session_mgr_state block (FUN_140033890): session_index
 * byte, 7 variable-length per-session records (FUN_140035130),
 * 23-byte tail (FUN_140034f60).  Used by the welcome trailer
 * (0x0b body), standalone 0x28 post-accept, and 0x28 re-broadcast
 * on phase transitions.
 */
int	write_session_mgr_state(struct ByteBuf *bb, struct Server *s,
		uint32_t conn_client_ts, uint32_t conn_rtt);

/*
 * Emit only the 23-byte session tail (FUN_140034f60) for a given
 * SessionDef.  Used by 0x28 (via write_session_mgr_state) and
 * 0x3e session results, which embeds one tail per completed
 * session before each per-car leaderboard record.
 */
int	write_session_tail(struct ByteBuf *bb, const struct SessionDef *def,
		uint16_t session_overtime_s, uint16_t pre_race_s);

/*
 * 23-byte session result header emitted inside 0x3e
 * SRV_SESSION_RESULTS.  Pcap-verified against kunos race-end emit;
 * differs from write_session_tail at byte +0x30 (dayOfWeekend-1 vs
 * timeMultiplier-1) and the u16 sched_field (P/Q=3, R=preRaceWaiting
 * per FUN_140034f60; NOT def->session_type 0/4/10).
 */
int	write_session_result_header(struct ByteBuf *bb,
		const struct SessionDef *def, uint16_t session_overtime_s,
		uint16_t pre_race_s);

/*
 * 0x36 leaderboard section parameterised by session type.  Default
 * caller write_leaderboard_section reads the CURRENT session type;
 * the 0x3e race-end emit passes the type of each completed session
 * in the result list, since a race has fields the others do not.
 */
/*
 * session_idx selects the per-car race-state source:
 *   -1                            the live leaderboard, connected cars only
 *   the running session           its results, from s->cars[j].race
 *   another one                   use s->cars[j].race_archive[session_idx]
 * The race-end 0x3e emit passes the index for each completed past
 * session so P/Q rows reflect what was true at that session's end
 * rather than the current race's live state.
 */
int	write_session_leaderboard_section(struct ByteBuf *bb,
		struct Server *s, uint8_t session_type, int session_idx,
		int results_ctx);

/*
 * Emit the assist_rules + leaderboard section from FUN_140034a40
 * in accServer.exe.  Used by the welcome trailer (0x0b body) and
 * by the standalone 0x36 leaderboard broadcast (prefixed with
 * u8 0x36).  Byte-exact to the exe: u32 + u8 + 3 u32 + u8 + u16
 * car_count + per-car FUN_140034210 entry + 2 u8 tail.
 */
int	write_trailer_weather_data(struct ByteBuf *bb, const struct Server *s);
int	write_leaderboard_section(struct ByteBuf *bb, struct Server *s);

/*
 * Single-car variant of the leaderboard record (the inner block
 * that FUN_140034210 emits per entry, byte-exact).  Used by the
 * 0x56 ACP_LOAD_SETUP reply to append the target car's own record
 * as a tail. cvar8 controls the 1-byte gated block, 0 for that reply.
 */
/*
 * race_src lets the caller substitute a non-live CarRaceState (e.g. an
 * archive snapshot for a completed prior session).  Pass NULL to use
 * the live ec->race.
 */
int	write_car_leaderboard_record(struct ByteBuf *bb,
		const struct Server *s, const struct CarEntry *ec,
		uint8_t cvar8, int in_race,
		const struct CarRaceState *race_src, int apply_results_tp);

/*
 * Build the 0x4e SRV_RATING_SUMMARY body for every used car
 * (welcome trailer fan-out and the periodic broadcast use the
 * same shape).  bb is appended to; ownership stays with the
 * caller.  Returns 0 on success, -1 on a writer error mid-build.
 */
int	build_rating_summary(struct ByteBuf *bb, const struct Server *s);

#endif /* ACCD_HANDSHAKE_H */
