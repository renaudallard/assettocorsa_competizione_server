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
 * chat.h -- chat command parser.
 *
 * Receives a UTF-8 chat string from a client and dispatches:
 *   - "/<command> ..." -> admin command (must be elevated)
 *   - "&swap <driver>" -> non-admin driver swap
 *   - else              -> regular chat broadcast
 *
 * The command set follows §8 / §8.1 of NOTEBOOK_B.md.
 *
 * The chat_do_* helpers are also called by console.c for the
 * stdin admin console, so the action + broadcast logic is
 * shared between in-game chat and the operator terminal.
 */

#ifndef ACCD_CHAT_H
#define ACCD_CHAT_H

#include <stddef.h>
#include <stdint.h>

#include "state.h"

/*
 * Server-originated SRV_CHAT_OR_STATE messages (admin announcements,
 * DSQ chat, kick/ban broadcasts) carry an EMPTY sender string, matching
 * the exe (FUN_140021680 / FUN_14001dae0 leave the reply sender wstring
 * zero-init); the chat_type byte (4 = Race Control banner) drives the
 * client rendering, not the sender label.
 */

/*
 * Process a chat message from c with the given UTF-8 text.
 * Returns 1 if the message was a command (admin or &swap) and
 * has been fully handled (no chat broadcast needed).  Returns 0
 * if it's a regular chat message that the caller should
 * broadcast via 0x2b.
 */
int	chat_process(struct Server *s, struct Conn *c, const char *text);

/* Utilities shared with console.c. */
int	chat_prefix(const char *s, const char *p);
int	chat_parse_int(const char *s, int *out);
/* chat_parse_int, also storing where the number ends in *endp. */
int	chat_parse_int_end(const char *s, int *out, const char **endp);
int	chat_car_by_racenum(struct Server *s, int num);

/*
 * Chat text as it may appear in the log: the argument of /admin is
 * the admin password, so the whole line is replaced.
 */
const char	*chat_log_text(const char *text);

/*
 * Sender name of a relayed player chat, built from the driver's
 * names. buf should hold CHAT_SENDER_SIZE bytes, enough for the
 * three names and their separators.
 */
#define CHAT_SENDER_SIZE	(3 * ACC_MAX_NAME_LEN)

void	chat_sender_name(const struct DriverInfo *d, char *buf,
	    size_t bufsz);

/* Build and broadcast a 0x2b system chat notification. */
void	chat_broadcast(struct Server *s, const char *text, uint8_t type);

/*
 * Build and broadcast a 0x2b chat message under a custom sender
 * name. The `say` admin-console command uses chat_type 0 so the
 * message lands in the AC2 client's chat panel rather than the
 * Race-Control overlay.
 */
void	chat_broadcast_as(struct Server *s, const char *sender,
	    const char *text, uint8_t chat_type);

/*
 * Action helpers.  Each performs the mutation, broadcasts to
 * in-game clients, and writes a human-readable reply to
 * reply[replysz] if non-NULL.
 */
void	chat_do_kick(struct Server *s, struct Conn *c, const char *args,
	    int permanent, char *reply, size_t replysz);
void	chat_do_penalty(struct Server *s, struct Conn *c, const char *cmd,
	    const char *args, int collision,
	    char *reply, size_t replysz);
void	chat_do_bop(struct Server *s, const char *args, int is_ballast,
	    char *reply, size_t replysz);
int	chat_do_track(struct Server *s, const char *args,
	    char *reply, size_t replysz);

/*
 * Rebroadcast the weekend-reset state after the caller has already
 * mutated server state via session_reset(s, 0): writes the cfg/current
 * snapshot, emits a 0x40 WeatherData update, and redelivers the 0x4b
 * welcome trailer to every authenticated peer.  Safe to call with no
 * connections.
 */
void	chat_weekend_reset_broadcast(struct Server *s);
void	chat_weekend_wrap_broadcast(struct Server *s);
int	chat_track_count(void);
const char *
	chat_track_name(int index);

#endif /* ACCD_CHAT_H */
