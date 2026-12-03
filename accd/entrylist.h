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
 * entrylist.h -- entrylist.json reader.
 *
 * Populates Server.cars[] with CarEntry records and DriverInfo
 * substructures from entrylist.json (UTF-16 LE per Kunos
 * convention).  Schema follows HB §III.4.
 */

#ifndef ACCD_ENTRYLIST_H
#define ACCD_ENTRYLIST_H

#include "state.h"

/*
 * Read cfg_dir/entrylist.json and populate s->cars[].  Sets
 * the `used` flag on each car that has an entry.  Returns the
 * number of cars loaded, or -1 on error.
 */
int	entrylist_load(struct Server *s, const char *cfg_dir);

/*
 * Write the cars on the server to results/<time>_entrylist.json, like
 * the exe (FUN_14001d0a0), for /manual entrylist and dumpEntryList.
 * With finish set, each car's finishing position is written as its
 * defaultGridPosition; the cars themselves are left alone.
 * cfg/entrylist.json is never touched.  The file name is stored in
 * path.  Returns 0 on success, -1 on I/O error.
 */
int	entrylist_save(const struct Server *s, int finish, char *path,
	    size_t pathsz);

/*
 * Read cfg_dir/bop.json (handbook §VI.3) into s->bop[], range-clamp,
 * and log it. File is optional; missing or unparseable yields
 * bop_count = 0. Lines for an unknown track are dropped. Returns
 * the number of entries loaded, or -1 on I/O error.
 */
int	bop_load(struct Server *s, const char *cfg_dir);

/*
 * Set car->ballast_kg / car->restrictor to the car's entrylist values
 * plus every bop.json line for s->track and car->car_model, clamped.
 * Called on every join.
 */
void	bop_apply(const struct Server *s, struct CarEntry *car);

#endif /* ACCD_ENTRYLIST_H */
