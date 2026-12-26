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
 * entrylist.c: entrylist.json reader.
 *
 * Accepts either UTF-16 LE (the format accServer.exe writes) or
 * plain UTF-8 (so the file can be edited by hand).  Detection is
 * by BOM sniffing, or a NUL second byte for UTF-16 LE without a
 * BOM; see decode_cfg_bytes in config.c for the same
 * logic used for configuration.json / settings.json / event.json.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "entrylist.h"
#include "io.h"
#include "json.h"
#include "log.h"
#include "prim.h"
#include "results.h"
#include "state.h"

#define EL_MAX_SIZE	(1u << 20)

static char *
read_file(const char *path, size_t *outlen)
{
	int fd = open(path, O_RDONLY);
	struct stat st;
	char *buf;
	ssize_t n;
	size_t off = 0;

	if (fd < 0)
		return NULL;
	if (fstat(fd, &st) < 0) { close(fd); return NULL; }
	if (st.st_size <= 0 || st.st_size > (off_t)EL_MAX_SIZE) {
		close(fd);
		return NULL;
	}
	buf = malloc((size_t)st.st_size);
	if (buf == NULL) { close(fd); return NULL; }
	while (off < (size_t)st.st_size) {
		n = read(fd, buf + off, (size_t)st.st_size - off);
		if (n < 0) {
			if (errno == EINTR) continue;
			free(buf); close(fd); return NULL;
		}
		if (n == 0) break;
		off += (size_t)n;
	}
	close(fd);
	*outlen = off;
	return buf;
}

static char *
decode_cfg_bytes(const char *in, size_t inlen)
{
	iconv_t cd;
	char *out, *outp;
	const char *inp;
	size_t outsz, inrem, outrem;

	/* Optional UTF-8 BOM: strip it. */
	if (inlen >= 3 &&
	    (unsigned char)in[0] == 0xef &&
	    (unsigned char)in[1] == 0xbb &&
	    (unsigned char)in[2] == 0xbf) {
		in += 3;
		inlen -= 3;
	}

	/*
	 * UTF-16 LE without a BOM, as tools that copy accServer.exe's
	 * format write it: a JSON document starts with an ASCII
	 * character, so a NUL as its second byte gives it away.
	 */
	if (inlen >= 2 && in[0] != 0 && in[1] == 0)
		goto utf16le;

	/* No UTF-16 LE BOM: return as UTF-8 verbatim. */
	if (inlen < 2 ||
	    (unsigned char)in[0] != 0xff ||
	    (unsigned char)in[1] != 0xfe) {
		out = malloc(inlen + 1);
		if (out == NULL)
			return NULL;
		if (inlen > 0)
			memcpy(out, in, inlen);
		out[inlen] = '\0';
		return out;
	}

	in += 2;
	inlen -= 2;
utf16le:
	cd = iconv_open("UTF-8", "UTF-16LE");
	if (cd == (iconv_t)-1)
		return NULL;
	outsz = inlen * 2 + 1;
	out = malloc(outsz);
	if (out == NULL) { iconv_close(cd); return NULL; }
	inp = in;
	inrem = inlen;
	outp = out;
	outrem = outsz - 1;
	if (iconv(cd, (char **)&inp, &inrem, &outp, &outrem) == (size_t)-1) {
		free(out);
		iconv_close(cd);
		return NULL;
	}
	*outp = '\0';
	iconv_close(cd);
	return out;
}

/*
 * Note the drivers of an entry for server_listed(), also those of the
 * entries past ACC_MAX_CARS, which have no car slot of their own.
 */
static void
list_drivers(struct Server *s, const struct json_node *e)
{
	const struct json_node *drivers = json_obj_get(e, "drivers");
	size_t i, n = json_arr_len(drivers);

	for (i = 0; i < n && i < ACC_MAX_DRIVERS_PER_CAR; i++) {
		const struct json_node *d = json_arr_at(drivers, i);
		struct ListedDriver *ld;
		const char *id = json_obj_get_str(d, "playerID");

		if (id == NULL || id[0] == '\0')
			continue;
		if (s->nlisted >= ACC_MAX_LISTED) {
			log_warn("entrylist: more than %d drivers, %s is not "
			    "listed", ACC_MAX_LISTED, id);
			return;
		}
		ld = &s->listed[s->nlisted++];
		utf8_copy(ld->steam_id, sizeof(ld->steam_id), id);
		ld->override_info =
		    json_obj_get_int(e, "overrideDriverInfo", 0) > 0;
		ld->driver_category =
		    (uint8_t)json_obj_get_int(d, "driverCategory", 0);
	}
}

int
entrylist_load(struct Server *s, const char *cfg_dir)
{
	char path[512];
	char *raw, *utf8;
	size_t rawlen;
	char err[256] = "";
	struct json_node *root;
	const struct json_node *entries;
	size_t i, n;
	int loaded = 0;

	snprintf(path, sizeof(path), "%s/entrylist.json", cfg_dir);
	raw = read_file(path, &rawlen);
	if (raw == NULL) {
		log_warn("entrylist: cannot read %s: %s",
		    path, strerror(errno));
		return -1;
	}
	utf8 = decode_cfg_bytes(raw, rawlen);
	free(raw);
	if (utf8 == NULL) {
		log_warn("entrylist: decode failed for %s", path);
		return -1;
	}
	root = json_parse(utf8, strlen(utf8), err, sizeof(err));
	free(utf8);
	if (root == NULL) {
		log_warn("entrylist: parse failed: %s", err);
		return -1;
	}

	/* exe FUN_140103f90:115 stores (0 < value), not raw truthiness. */
	s->force_entry_list = json_obj_get_int(root,
	    "forceEntryList", 0) > 0;
	s->nlisted = 0;
	s->entrylist_version = (uint32_t)json_obj_get_int(root,
	    "configVersion", 0);

	entries = json_obj_get(root, "entries");
	n = json_arr_len(entries);
	for (i = 0; i < n; i++)
		list_drivers(s, json_arr_at(entries, i));
	if (n > ACC_MAX_CARS)
		n = ACC_MAX_CARS;

	for (i = 0; i < n; i++) {
		const struct json_node *e = json_arr_at(entries, i);
		const struct json_node *drivers;
		struct CarEntry *car = &s->cars[i];
		size_t dj, dn;

		car->car_id = (uint16_t)(ACC_CAR_ID_BASE + i);
		car->entry_item = 1;
		/*
		 * Entrylist entries are templates: the actual
		 * `used` flag is set when a client claims this
		 * slot via the handshake.  Preloaded driver names,
		 * ballast, restrictor, etc. survive that
		 * transition.
		 */
		/*
		 * The exe ServerEntryListItem ctor (FUN_140103f90:74) seeds
		 * raceNumber to -1 and keeps it when the key is absent.  A
		 * forceEntryList slot missing raceNumber therefore emits
		 * 0xffff on the wire, not the slot index.
		 */
		car->race_number = json_obj_get_int(e, "raceNumber", -1);
		{
			/*
			 * The exe keeps forcedCarModel as a 32-bit value; we
			 * store uint8, so treat an out-of-range value (negative
			 * or >= 0xff) as unset rather than truncating it into a
			 * valid model id (e.g. 256 -> 0 would force model 0).
			 */
			int fm = json_obj_get_int(e, "forcedCarModel", -1);
			if (fm < 0 || fm > 0xfe)
				fm = 0xff;	/* unset sentinel */
			car->car_model = (uint8_t)fm;
		}
		car->forced_car_model = car->car_model;
		if (car->car_model == 0xff)
			car->car_model = 0;
		/*
		 * exe ctor FUN_140103f90 seeds +0x6d to 1 (default on); the
		 * reader FUN_140104340:414 stores (0 < value), not != 0.
		 */
		car->override_car_model_custom = (uint8_t)
		    (json_obj_get_int(e, "overrideCarModelForCustomCar", 1)
		    > 0);
		{
			/*
			 * Normalise defaultGridPosition to 0-based, matching
			 * the exe (FUN_140104340:299-306): store JSON value-1,
			 * with JSON 0 / absent / negative meaning unset (-1).
			 * Both consumers (session.c, handshake.c) then read it
			 * directly as a 0-based slot.
			 */
			int gp = json_obj_get_int(e, "defaultGridPosition", 0);
			car->default_grid_position = (gp < 1) ? -1 : gp - 1;
		}
		{
			/*
			 * Clamp ballast to [-40, 40] kg before the int8 cast so
			 * an out-of-range entrylist value cannot wrap (e.g. 200
			 * -> -56, flipping a heavy ballast to a negative one),
			 * matching the exe (FUN_140023700:298-307) and the admin
			 * /ballast clamp.
			 */
			int kg = json_obj_get_int(e, "ballastKg", 0);
			if (kg < -40) kg = -40;
			if (kg > 40) kg = 40;
			car->base_ballast_kg = (int8_t)kg;
			car->ballast_kg = car->base_ballast_kg;
		}
		{
			/*
			 * restrictor is an integer PERCENT in the JSON (exe
			 * FUN_140104340:460-477 reads it as int, stores *0.01);
			 * clamp to [0, 20] % (exe FUN_140023700:308-317) and keep
			 * the normalised 0..0.20 fraction the wire / BoP path
			 * expects.
			 */
			int rest = json_obj_get_int(e, "restrictor", 0);
			if (rest < 0) rest = 0;
			if (rest > 20) rest = 20;
			car->base_restrictor = (float)rest * 0.01f;
			car->restrictor = car->base_restrictor;
		}
		{
			int ddi = json_obj_get_int(e, "defaultDriverIndex", 0);
			/*
			 * Clamp to the per-car driver-array bound so a
			 * mistaken "defaultDriverIndex": 200 in
			 * entrylist.json doesn't seed an out-of-range
			 * current_driver_index that later handlers (h_chat,
			 * write_car_leaderboard_record, swap-state) would
			 * dereference past the 4-element drivers[] array.
			 */
			if (ddi < 0)
				ddi = 0;
			if (ddi >= ACC_MAX_DRIVERS_PER_CAR)
				ddi = ACC_MAX_DRIVERS_PER_CAR - 1;
			car->current_driver_index = (uint8_t)ddi;
		}
		car->is_server_admin = (uint8_t)json_obj_get_int(e,
		    "isServerAdmin", 0);
		utf8_copy(car->team_name, sizeof(car->team_name),
		    json_obj_get_str(e, "teamName"));
		utf8_copy(car->custom_car, sizeof(car->custom_car),
		    json_obj_get_str(e, "customCar"));

		drivers = json_obj_get(e, "drivers");
		dn = json_arr_len(drivers);
		if (dn > ACC_MAX_DRIVERS_PER_CAR)
			dn = ACC_MAX_DRIVERS_PER_CAR;
		car->driver_count = (uint8_t)dn;
		for (dj = 0; dj < dn; dj++) {
			const struct json_node *dnode =
			    json_arr_at(drivers, dj);
			struct DriverInfo *d = &car->drivers[dj];

			utf8_copy(d->first_name, sizeof(d->first_name),
			    json_obj_get_str(dnode, "firstName"));
			utf8_copy(d->last_name, sizeof(d->last_name),
			    json_obj_get_str(dnode, "lastName"));
			utf8_copy(d->short_name, sizeof(d->short_name),
			    json_obj_get_str(dnode, "shortName"));
			utf8_copy(d->steam_id, sizeof(d->steam_id),
			    json_obj_get_str(dnode, "playerID"));
			d->driver_category = (uint8_t)json_obj_get_int(
			    dnode, "driverCategory", 0);
			d->nationality = (uint16_t)json_obj_get_int(
			    dnode, "nationality", 0);
		}
		/*
		 * Clamp current_driver_index against the actual driver count now
		 * that driver_count has been set (it was set after the index
		 * was read from defaultDriverIndex).  A JSON value >= driver_count
		 * would silently read a zeroed driver slot otherwise.
		 */
		if (car->current_driver_index >= car->driver_count)
			car->current_driver_index = 0;
		/*
		 * Derive cup_category from the default driver's category,
		 * matching the 0x36 leaderboard cup byte: Bronze->Am,
		 * Silver->ProAm, Gold/Platinum->Pro, else 4.  The exe has no
		 * cupCategory entrylist key; it derives the same way.
		 */
		switch (car->drivers[car->current_driver_index].driver_category) {
		case 0:	 car->cup_category = 2; break;	/* Bronze -> Am */
		case 1:	 car->cup_category = 3; break;	/* Silver -> ProAm */
		case 2:
		case 3:	 car->cup_category = 0; break;	/* Gold/Plat -> Pro */
		default: car->cup_category = 4; break;
		}
		/*
		 * Team-entry sanity, mirroring the exe (FUN_140023700:
		 * 362-366): a multi-driver entry with overrideDriverInfo:0
		 * fails to populate co-driver names in the exe.  accd reads
		 * names from the entrylist regardless, so this is advisory,
		 * but surface the same operator hint.
		 */
		if (dn > 1 &&
		    json_obj_get_int(e, "overrideDriverInfo", 0) == 0)
			log_warn("entrylist: entry %zu has %zu drivers but "
			    "overrideDriverInfo:0 - fill out driver names "
			    "for teams", i, dn);
		loaded++;
	}

	/*
	 * Team-entry expansion: an entrylist entry with >1 registered
	 * drivers under forceEntryList=1 is a kunos "team entry".
	 * Kunos allocates a separate car_id per driver in the entry
	 * but every car shares the entry-level fields (raceNumber,
	 * car_model, team_name, drivers[], driver_count, ballast,
	 * restrictor, ...).  Mirror by replicating the proto slot's
	 * entry-level state into companion slots starting after the
	 * last loaded entry.  Each member of the group (anchor and
	 * companions) has team_entry_id == anchor_slot.  Standalone
	 * single-driver entries leave team_entry_id at its -1 default
	 * so every group-iteration path short-circuits to the legacy
	 * 1:1 conn->car invariant.
	 */
	if (s->force_entry_list) {
		int next_free = loaded;
		for (i = 0; i < (size_t)loaded; i++) {
			struct CarEntry *anchor = &s->cars[i];
			int dn = anchor->driver_count;
			int companion;

			if (dn <= 1)
				continue;
			if (next_free + (dn - 1) > ACC_MAX_CARS) {
				log_warn("entrylist: team entry %zu needs "
				    "%d slots but %d remaining; "
				    "truncating team", i, dn,
				    ACC_MAX_CARS - next_free);
				dn = ACC_MAX_CARS - next_free + 1;
				if (dn < 2)
					break;
			}
			anchor->team_entry_id = (int8_t)i;
			/*
			 * Initial swap_state[] for the anchor: all team
			 * drivers at state 2 (CONNECTED / IN_TEAM).
			 * Pcap (run_swap_multi.sh, 2026-05-13) shows
			 * kunos's first 0x47 for the anchor car carries
			 * [2, 2] for a 2-driver team.  Companions
			 * (below) get [2, 1, 1, ...]: driver 0 at
			 * state 2 plus driver 1+ at state 1 (REGISTERED
			 * but-not-in-this-seat).
			 */
			for (int d = 0; d < anchor->driver_count &&
			    d < ACC_MAX_DRIVERS_PER_CAR; d++)
				anchor->swap_state[d] = 2;
			for (companion = 1; companion < dn; companion++) {
				int cslot = next_free++;
				struct CarEntry *c = &s->cars[cslot];
				int d;

				/* car_id is server-assigned per slot index;
				 * keep it (server_init set it). */
				c->race_number = anchor->race_number;
				c->car_model = anchor->car_model;
				c->forced_car_model = anchor->forced_car_model;
				c->cup_category = anchor->cup_category;
				c->nationality = anchor->nationality;
				memcpy(c->team_name, anchor->team_name,
				    sizeof(c->team_name));
				c->default_grid_position =
				    anchor->default_grid_position;
				c->ballast_kg = anchor->ballast_kg;
				c->restrictor = anchor->restrictor;
				c->base_ballast_kg = anchor->base_ballast_kg;
				c->base_restrictor = anchor->base_restrictor;
				memcpy(c->custom_car, anchor->custom_car,
				    sizeof(c->custom_car));
				c->current_driver_index =
				    anchor->current_driver_index;
				c->driver_count = anchor->driver_count;
				c->is_server_admin = anchor->is_server_admin;
				c->entry_item = 1;
				memcpy(c->drivers, anchor->drivers,
				    sizeof(c->drivers));
				c->team_entry_id = (int8_t)i;
				/*
				 * Companion's initial swap_state:
				 *   driver 0 = 2 (the team's primary slot)
				 *   driver 1+ = 1 (registered)
				 * Matches kunos's [2, 1] for the companion
				 * car in the run_swap_multi pcap.
				 */
				c->swap_state[0] = 2;
				for (d = 1; d < c->driver_count &&
				    d < ACC_MAX_DRIVERS_PER_CAR; d++)
					c->swap_state[d] = 1;
			}
			log_info("entrylist: team entry %zu (race %d) "
			    "expanded to %d slots", i,
			    (int)anchor->race_number, dn);
		}
	}

	json_free(root);
	log_info("entrylist: loaded %d cars from %s", loaded, path);
	return loaded;
}

/*
 * Write a JSON escape of s into out (NUL-terminated).  Enough for
 * the fields we emit (names, steam IDs); handles ASCII controls,
 * quote, backslash.  Caller's buffer must be big enough; we cap at
 * roughly 2x input.
 */
static void
json_escape(char *out, size_t outsz, const char *s)
{
	size_t o = 0;

	if (s == NULL) {
		if (outsz > 0) out[0] = '\0';
		return;
	}
	for (; *s != '\0' && o + 2 < outsz; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') {
			if (o + 3 >= outsz) break;
			out[o++] = '\\';
			out[o++] = (char)c;
		} else if (c < 0x20) {
			if (o + 7 >= outsz) break;
			o += (size_t)snprintf(out + o, outsz - o,
			    "\\u%04x", c);
		} else {
			out[o++] = (char)c;
		}
	}
	if (o < outsz)
		out[o] = '\0';
	else if (outsz > 0)
		out[outsz - 1] = '\0';
}

/*
 * A car is on the server when its slot is in use.  A team entry is
 * when any of its slots is: the anchor holds the entry, but the driver
 * in it may be the one who is away.
 */
static int
entry_in_use(const struct Server *s, int i)
{
	int j;

	if (s->cars[i].used)
		return 1;
	if (s->cars[i].team_entry_id != i)
		return 0;
	for (j = 0; j < ACC_MAX_CARS; j++)
		if (s->cars[j].used && s->cars[j].team_entry_id == i)
			return 1;
	return 0;
}

/*
 * 0-based grid position of the entry held by slot i, or -1.  Each
 * driver of a team has a slot and a car of their own, whether still on
 * the server or not, so take the best of them.  With finish set, the
 * best finishing position wins and the entry value is only used when
 * no car of the entry has one: a teammate who never raced must not
 * hand the entry their configured grid slot.
 */
static int
entry_grid_position(const struct Server *s, int i, int finish)
{
	const struct CarEntry *car;
	int pass, j, g, best = -1;

	for (pass = finish ? 0 : 1; pass < 2 && best < 0; pass++) {
		for (j = 0; j < ACC_MAX_CARS; j++) {
			car = &s->cars[j];
			if (j != i && (s->cars[i].team_entry_id != i ||
			    car->team_entry_id != i))
				continue;
			g = pass == 0 ? car->race.position - 1
			    : car->default_grid_position;
			if (g >= 0 && (best < 0 || g < best))
				best = g;
		}
	}
	return best;
}

int
entrylist_save(const struct Server *s, int finish, char *path,
    size_t pathsz)
{
	char tmp_path[520];
	char ts[32];
	struct tm tm;
	time_t now;
	FILE *fp;
	int i, first_entry = 1;

	now = time(NULL);
	localtime_r(&now, &tm);
	strftime(ts, sizeof(ts), "%y%m%d_%H%M%S", &tm);
	if (results_new_path(path, pathsz, ts, "entrylist") < 0)
		return -1;
	fp = atomic_open(tmp_path, sizeof(tmp_path), path,
	    "entrylist_save");
	if (fp == NULL)
		return -1;
	fputs("{\n  \"entries\": [\n", fp);
	for (i = 0; i < ACC_MAX_CARS; i++) {
		const struct CarEntry *car = &s->cars[i];
		int d, grid;
		char buf[512];

		/*
		 * Team-entry companion slots share the anchor's entry-
		 * level fields (raceNumber, car_model, drivers[], ...).
		 * Emit only once per group (at the anchor) so the next
		 * load doesn't see each companion as a fresh entry.
		 * team_entry_id == self means anchor; > anchor means
		 * companion.
		 */
		if (car->team_entry_id >= 0 && car->team_entry_id != i)
			continue;
		if (!entry_in_use(s, i))
			continue;
		if (!first_entry)
			fputs(",\n", fp);
		first_entry = 0;
		fputs("    {\n", fp);
		fprintf(fp, "      \"raceNumber\": %d,\n",
		    (int)car->race_number);
		fprintf(fp, "      \"forcedCarModel\": %d,\n",
		    car->forced_car_model == 0xff ? -1
		    : (int)car->forced_car_model);
		fprintf(fp, "      \"overrideCarModelForCustomCar\": %d,\n",
		    (int)car->override_car_model_custom);
		grid = entry_grid_position(s, i, finish);
		fprintf(fp, "      \"defaultGridPosition\": %d,\n",
		    grid < 0 ? 0 : grid + 1);
		/*
		 * The entrylist values, not the live ones: bop.json and
		 * admin commands would otherwise be folded into the file
		 * and applied again on the next load.
		 */
		fprintf(fp, "      \"ballastKg\": %d,\n",
		    (int)car->base_ballast_kg);
		fprintf(fp, "      \"restrictor\": %d,\n",
		    (int)(car->base_restrictor * 100.0f + 0.5f));
		fprintf(fp, "      \"defaultDriverIndex\": %d,\n",
		    (int)car->current_driver_index);
		json_escape(buf, sizeof(buf), car->team_name);
		fprintf(fp, "      \"teamName\": \"%s\",\n", buf);
		if (car->custom_car[0] != '\0') {
			json_escape(buf, sizeof(buf), car->custom_car);
			fprintf(fp, "      \"customCar\": \"%s\",\n", buf);
		}
		fputs("      \"overrideDriverInfo\": 1,\n", fp);
		fprintf(fp, "      \"isServerAdmin\": %d,\n",
		    car->is_server_admin ? 1 : 0);
		fputs("      \"drivers\": [\n", fp);
		for (d = 0; d < car->driver_count; d++) {
			const struct DriverInfo *di = &car->drivers[d];

			if (d > 0)
				fputs(",\n", fp);
			fputs("        {\n", fp);
			json_escape(buf, sizeof(buf), di->first_name);
			fprintf(fp, "          \"firstName\": \"%s\",\n", buf);
			json_escape(buf, sizeof(buf), di->last_name);
			fprintf(fp, "          \"lastName\": \"%s\",\n", buf);
			json_escape(buf, sizeof(buf), di->short_name);
			fprintf(fp, "          \"shortName\": \"%s\",\n", buf);
			json_escape(buf, sizeof(buf), di->steam_id);
			fprintf(fp, "          \"playerID\": \"%s\",\n", buf);
			fprintf(fp, "          \"driverCategory\": %d,\n",
			    (int)di->driver_category);
			fprintf(fp, "          \"nationality\": %d\n",
			    (int)di->nationality);
			fputs("        }", fp);
		}
		fputs("\n      ]\n    }", fp);
	}
	fprintf(fp, "\n  ],\n  \"forceEntryList\": %d,\n  \"configVersion\": 1\n}\n",
	    s->force_entry_list ? 1 : 0);
	if (atomic_close(fp, tmp_path, path, "entrylist_save") < 0)
		return -1;
	log_info("entrylist_save: wrote %s", path);
	return 0;
}

/*
 * Load, range-clamp and log cfg/bop.json (FUN_140023700). A line
 * whose track is not a known track name can never match the server
 * track and is dropped with the same warning the exe prints.
 */
int
bop_load(struct Server *s, const char *cfg_dir)
{
	char path[512];
	char *raw, *utf8;
	size_t rawlen;
	char err[256] = "";
	struct json_node *root;
	const struct json_node *entries;
	size_t i, n;

	s->bop_count = 0;

	snprintf(path, sizeof(path), "%s/bop.json", cfg_dir);
	raw = read_file(path, &rawlen);
	if (raw == NULL) {
		/* Optional file: not present is normal. */
		return 0;
	}
	utf8 = decode_cfg_bytes(raw, rawlen);
	free(raw);
	if (utf8 == NULL) {
		log_warn("bop: decode failed for %s", path);
		return -1;
	}
	root = json_parse(utf8, strlen(utf8), err, sizeof(err));
	free(utf8);
	if (root == NULL) {
		log_warn("bop: parse failed: %s", err);
		return -1;
	}

	entries = json_obj_get(root, "entries");
	n = json_arr_len(entries);
	for (i = 0; i < n && s->bop_count < ACC_MAX_BOP; i++) {
		const struct json_node *e = json_arr_at(entries, i);
		const char *tname = json_obj_get_str(e, "track");
		int model = json_obj_get_int(e, "carModel", -1);
		int kg = json_obj_get_int(e, "ballastKg", 0);
		int rest = json_obj_get_int(e, "restrictor", 0);
		struct BoPEntry *out;

		if (tname == NULL || model < 0 || model > 255)
			continue;
		/* Clamp to the exe's BoP range: ballast [-40, 40] kg,
		 * restrictor [0, 20] % (FUN_140023700). */
		if (kg < -40)
			kg = -40;
		if (kg > 40)
			kg = 40;
		if (rest < 0)
			rest = 0;
		if (rest > 20)
			rest = 20;
		log_info("bop: carmodel %d B:%d|R:%d for track %s",
		    model, kg, rest, tname);
		if (!track_known(tname)) {
			log_warn("Track %s doesn't exist, BoP line is ignored",
			    tname);
			continue;
		}
		out = &s->bop[s->bop_count++];
		snprintf(out->track, sizeof(out->track), "%s", tname);
		out->car_model = (uint8_t)model;
		out->ballast_kg = (int8_t)kg;
		out->restrictor = (float)rest * 0.01f;
	}
	json_free(root);
	log_info("bop.json: %d entries loaded", s->bop_count);
	return s->bop_count;
}

/*
 * Set the live BoP of a car that is joining: its entrylist values plus
 * every bop.json line for the server track and the car's model, with
 * the sum clamped to [-40, 40] kg and [0, 20] % (FUN_140025690). The
 * exe works this out again on every join, reconnects included, so the
 * lines never add up twice and an admin /ballast or /restrictor lasts
 * only until the car rejoins.
 */
void
bop_apply(const struct Server *s, struct CarEntry *car)
{
	const struct BoPEntry *b;
	float rest;
	int i, kg;

	kg = car->base_ballast_kg;
	rest = car->base_restrictor;
	for (i = 0; i < s->bop_count; i++) {
		b = &s->bop[i];
		if (b->car_model != car->car_model ||
		    strcmp(b->track, s->track) != 0)
			continue;
		kg += b->ballast_kg;
		rest += b->restrictor;
	}
	if (kg < -40)
		kg = -40;
	if (kg > 40)
		kg = 40;
	if (rest > 0.2f)
		rest = 0.2f;
	car->ballast_kg = (int8_t)kg;
	car->restrictor = rest;
}
