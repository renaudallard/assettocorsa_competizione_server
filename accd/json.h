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
 * json.h -- minimal recursive-descent JSON parser.
 *
 * Builds an in-memory tree from a UTF-8 byte buffer.  Supports
 * objects, arrays, strings, numbers, booleans, null.  String
 * escapes \" \\ \/ \b \f \n \r \t \uXXXX are decoded.
 *
 * Storage strategy: one slab allocation per parse.  Nodes are
 * bump-allocated from the slab; strings are unescaped in-place
 * when possible or copied into a separate slab region.  The
 * caller frees the entire tree with json_free() in O(1).
 *
 * The parser is intentionally minimal: no streaming, no number
 * precision beyond what strtod can do.  UTF-16 surrogate pairs
 * in \uXXXX escapes are decoded; lone surrogates become U+FFFD.
 * Good enough for the
 * ACC config files which are small (entrylist.json is the
 * largest at maybe 10 KB for a full grid).
 */

#ifndef ACCD_JSON_H
#define ACCD_JSON_H

#include <stddef.h>

enum json_kind {
	JSON_NULL = 0,
	JSON_BOOL,
	JSON_NUM,
	JSON_STR,
	JSON_ARR,
	JSON_OBJ
};

struct json_node;

struct json_pair {
	const char	*key;	/* NUL-terminated, owned by the slab */
	struct json_node *val;
};

struct json_node {
	enum json_kind	kind;
	union {
		int	 b;	/* JSON_BOOL */
		double	 num;	/* JSON_NUM */
		const char *s;	/* JSON_STR (NUL-terminated) */
		struct {
			struct json_node **items;
			size_t		 count;
		} arr;
		struct {
			struct json_pair *pairs;
			size_t		 count;
		} obj;
	} u;
};

/*
 * Parse a UTF-8 JSON document.  Returns the root node on success
 * (always non-NULL), or NULL on error with err filled in.
 *
 * The returned tree must be freed with json_free().
 */
struct json_node *
	json_parse(const char *src, size_t len, char *err, size_t errsz);

/* Release the entire tree returned by json_parse. */
void	json_free(struct json_node *root);

/* ----- accessors -------------------------------------------------- */

/* Object lookups: return NULL/default if key missing or wrong kind. */
const struct json_node *
	json_obj_get(const struct json_node *obj, const char *key);
const char *
	json_obj_get_str(const struct json_node *obj, const char *key);
int	json_obj_get_int(const struct json_node *obj, const char *key, int def);
double	json_obj_get_num(const struct json_node *obj, const char *key, double def);
/* json_obj_get_num clamped to the float range, as a float. */
float	json_obj_get_float(const struct json_node *obj, const char *key,
	    float def);
int	json_obj_get_bool(const struct json_node *obj, const char *key, int def);

/* Array accessors. */
size_t	json_arr_len(const struct json_node *arr);
const struct json_node *
	json_arr_at(const struct json_node *arr, size_t i);

#endif /* ACCD_JSON_H */
