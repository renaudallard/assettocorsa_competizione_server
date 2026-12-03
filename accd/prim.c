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
 * prim.c -- primitive readers / writers.
 *
 * Hand-rolled little-endian to avoid endian.h portability issues
 * (OpenBSD has it, Linux glibc has it but musl doesn't, macOS
 * doesn't).  All operations work on byte arrays directly.
 */

#define _POSIX_C_SOURCE 200809L

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "prim.h"
#include "io.h"

void
rd_init(struct Reader *r, const void *body, size_t len)
{
	r->p = (const unsigned char *)body;
	r->end = r->p + len;
}

size_t
rd_remaining(const struct Reader *r)
{
	return (size_t)(r->end - r->p);
}

int
rd_eof(const struct Reader *r)
{
	return r->p >= r->end;
}

int
rd_u8(struct Reader *r, uint8_t *out)
{
	if (rd_remaining(r) < 1)
		return -1;
	*out = *r->p++;
	return 0;
}

int
rd_u16(struct Reader *r, uint16_t *out)
{
	if (rd_remaining(r) < 2)
		return -1;
	*out = (uint16_t)r->p[0] | ((uint16_t)r->p[1] << 8);
	r->p += 2;
	return 0;
}

int
rd_u32(struct Reader *r, uint32_t *out)
{
	if (rd_remaining(r) < 4)
		return -1;
	*out = (uint32_t)r->p[0] |
	    ((uint32_t)r->p[1] << 8) |
	    ((uint32_t)r->p[2] << 16) |
	    ((uint32_t)r->p[3] << 24);
	r->p += 4;
	return 0;
}

int
rd_u64(struct Reader *r, uint64_t *out)
{
	if (rd_remaining(r) < 8)
		return -1;
	*out = (uint64_t)r->p[0] |
	    ((uint64_t)r->p[1] << 8) |
	    ((uint64_t)r->p[2] << 16) |
	    ((uint64_t)r->p[3] << 24) |
	    ((uint64_t)r->p[4] << 32) |
	    ((uint64_t)r->p[5] << 40) |
	    ((uint64_t)r->p[6] << 48) |
	    ((uint64_t)r->p[7] << 56);
	r->p += 8;
	return 0;
}

int
rd_i32(struct Reader *r, int32_t *out)
{
	uint32_t u;

	if (rd_u32(r, &u) < 0)
		return -1;
	*out = (int32_t)u;
	return 0;
}

int
rd_i16(struct Reader *r, int16_t *out)
{
	uint16_t u;

	if (rd_u16(r, &u) < 0)
		return -1;
	*out = (int16_t)u;
	return 0;
}

int
rd_f32(struct Reader *r, float *out)
{
	uint32_t u;

	if (rd_u32(r, &u) < 0)
		return -1;
	memcpy(out, &u, 4);
	return 0;
}

int
rd_f64(struct Reader *r, double *out)
{
	uint64_t u;

	if (rd_u64(r, &u) < 0)
		return -1;
	memcpy(out, &u, 8);
	return 0;
}

int
rd_skip(struct Reader *r, size_t n)
{
	if (rd_remaining(r) < n)
		return -1;
	r->p += n;
	return 0;
}

/*
 * Encode one Unicode code point as UTF-8.  Writes 1..4 bytes to dst
 * and returns the byte count, or 0 if cp is invalid (replaced with
 * U+FFFD by the caller if desired).
 */
static size_t
utf8_encode(uint32_t cp, char dst[4])
{
	if (cp < 0x80) {
		dst[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		dst[0] = (char)(0xC0 | (cp >> 6));
		dst[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		dst[0] = (char)(0xE0 | (cp >> 12));
		dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		dst[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	if (cp < 0x110000) {
		dst[0] = (char)(0xF0 | (cp >> 18));
		dst[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
		dst[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
		dst[3] = (char)(0x80 | (cp & 0x3F));
		return 4;
	}
	return 0;
}

/*
 * Decode one UTF-8 code point from src..src+srclen.  Returns the
 * byte count consumed (1..4) and sets *out_cp.  Returns 0 on
 * malformed input.
 */
static size_t
utf8_decode(const char *src, size_t srclen, uint32_t *out_cp)
{
	const unsigned char *s = (const unsigned char *)src;
	uint32_t cp;
	size_t need;

	if (srclen == 0)
		return 0;
	if ((s[0] & 0x80) == 0) {
		*out_cp = s[0];
		return 1;
	}
	if ((s[0] & 0xE0) == 0xC0) {
		need = 2;
		cp = s[0] & 0x1F;
	} else if ((s[0] & 0xF0) == 0xE0) {
		need = 3;
		cp = s[0] & 0x0F;
	} else if ((s[0] & 0xF8) == 0xF0) {
		need = 4;
		cp = s[0] & 0x07;
	} else {
		return 0;
	}
	if (srclen < need)
		return 0;
	for (size_t i = 1; i < need; i++) {
		if ((s[i] & 0xC0) != 0x80)
			return 0;
		cp = (cp << 6) | (s[i] & 0x3F);
	}
	*out_cp = cp;
	return need;
}

int
rd_can_str_a(const struct Reader *r)
{
	uint8_t cnt;

	if (rd_remaining(r) < 1)
		return 0;
	cnt = *r->p;
	return rd_remaining(r) >= 1 + (size_t)cnt * 4;
}

int
rd_str_a(struct Reader *r, char **out)
{
	const unsigned char *start = r->p;
	uint8_t cnt;
	char *buf, *p;
	size_t alloc, used, i;

	if (rd_u8(r, &cnt) < 0)
		return -1;
	/* Worst case: 4 UTF-8 bytes per code point + NUL. */
	alloc = (size_t)cnt * 4 + 1;
	if (rd_remaining(r) < (size_t)cnt * 4 ||
	    (buf = malloc(alloc)) == NULL) {
		r->p = start;
		return -1;
	}
	p = buf;
	used = 0;
	for (i = 0; i < cnt; i++) {
		uint32_t cp = 0;
		size_t n;
		char tmp[4];

		if (rd_u32(r, &cp) < 0) {
			free(buf);
			r->p = start;
			return -1;
		}
		/*
		 * Lone UTF-16 surrogates are not valid scalar values;
		 * utf8_encode would emit the forbidden WTF-8 form (e.g.
		 * ED A0 80), so a malicious name could plant invalid
		 * UTF-8 in results / ratings JSON.  Replace with U+FFFD,
		 * matching rd_str_b.
		 */
		if (cp >= 0xD800 && cp <= 0xDFFF)
			cp = 0xFFFD;
		/*
		 * Replace C0 controls + DEL with '?' so a malicious
		 * name / chat string can't inject newlines into
		 * log_kunos stdout lines (which downstream log
		 * scrapers like accweb parse with line-anchored
		 * regexes).  Done at the reader so every consumer
		 * (log, wire echo, results JSON) sees a sanitized
		 * value without ad-hoc filtering at each site.
		 */
		if (cp < 0x20 || cp == 0x7f)
			cp = '?';
		n = utf8_encode(cp, tmp);
		if (n == 0) {
			/* Replace invalid with U+FFFD. */
			tmp[0] = (char)0xEF;
			tmp[1] = (char)0xBF;
			tmp[2] = (char)0xBD;
			n = 3;
		}
		memcpy(p + used, tmp, n);
		used += n;
	}
	p[used] = '\0';
	*out = buf;
	return 0;
}

int
rd_str_b(struct Reader *r, char **out)
{
	/*
	 * Cap Format-B strings at 4096 codepoints (~12 KiB utf-8).
	 * No legitimate ACC wire string comes near this — the longest
	 * field is the 0x45-byte serverName, the 20-char steam_id, or
	 * a ~32-char track name.  The untrusted u16 length could
	 * otherwise force a 196 KiB allocation per call, and 30 peers
	 * concurrently streaming crafted handshakes would push the
	 * server into transient multi-MB spikes.
	 */
	enum { RD_STR_B_MAX = 4096 };
	const unsigned char *start = r->p;
	uint16_t units;
	char *buf;
	size_t alloc, used, i;

	if (rd_u16(r, &units) < 0)
		return -1;
	alloc = (size_t)units * 3 + 1;
	if (units > RD_STR_B_MAX ||
	    rd_remaining(r) < (size_t)units * 2 ||
	    (buf = malloc(alloc)) == NULL) {
		r->p = start;
		return -1;
	}
	used = 0;
	for (i = 0; i < units; i++) {
		uint16_t u = 0;
		uint32_t cp;
		size_t n;
		char tmp[4];

		if (rd_u16(r, &u) < 0) {
			free(buf);
			r->p = start;
			return -1;
		}
		cp = u;
		/*
		 * Surrogate pairs are not handled (the protocol does
		 * not appear to use any non-BMP code points).  A
		 * lone surrogate is replaced with U+FFFD.
		 */
		if (cp >= 0xD800 && cp <= 0xDFFF)
			cp = 0xFFFD;
		/* C0 controls + DEL -> '?'; see rd_str_a for rationale. */
		if (cp < 0x20 || cp == 0x7f)
			cp = '?';
		n = utf8_encode(cp, tmp);
		if (n == 0)
			continue;
		memcpy(buf + used, tmp, n);
		used += n;
	}
	buf[used] = '\0';
	*out = buf;
	return 0;
}

int
rd_str_raw(struct Reader *r, char **out)
{
	const unsigned char *start = r->p;
	uint16_t n;
	char *buf;
	size_t i;

	if (rd_u16(r, &n) < 0)
		return -1;
	if (rd_remaining(r) < n || (buf = malloc((size_t)n + 1)) == NULL) {
		r->p = start;
		return -1;
	}
	for (i = 0; i < n; i++) {
		unsigned char b = r->p[i];
		/* C0 controls + DEL -> '?'; see rd_str_a for rationale. */
		if (b < 0x20 || b == 0x7f)
			b = '?';
		buf[i] = (char)b;
	}
	buf[n] = '\0';
	r->p += n;
	*out = buf;
	return 0;
}

/* ----- writers ---------------------------------------------------- */

int
wr_u8(struct ByteBuf *bb, uint8_t v)
{
	return bb_append_u8(bb, v);
}

int
wr_u16(struct ByteBuf *bb, uint16_t v)
{
	unsigned char b[2];

	b[0] = (unsigned char)(v & 0xff);
	b[1] = (unsigned char)((v >> 8) & 0xff);
	return bb_append(bb, b, 2);
}

int
wr_u32(struct ByteBuf *bb, uint32_t v)
{
	unsigned char b[4];

	b[0] = (unsigned char)(v & 0xff);
	b[1] = (unsigned char)((v >> 8) & 0xff);
	b[2] = (unsigned char)((v >> 16) & 0xff);
	b[3] = (unsigned char)((v >> 24) & 0xff);
	return bb_append(bb, b, 4);
}

int
wr_u64(struct ByteBuf *bb, uint64_t v)
{
	unsigned char b[8];

	b[0] = (unsigned char)(v & 0xff);
	b[1] = (unsigned char)((v >> 8) & 0xff);
	b[2] = (unsigned char)((v >> 16) & 0xff);
	b[3] = (unsigned char)((v >> 24) & 0xff);
	b[4] = (unsigned char)((v >> 32) & 0xff);
	b[5] = (unsigned char)((v >> 40) & 0xff);
	b[6] = (unsigned char)((v >> 48) & 0xff);
	b[7] = (unsigned char)((v >> 56) & 0xff);
	return bb_append(bb, b, 8);
}

int
wr_i32(struct ByteBuf *bb, int32_t v)
{
	return wr_u32(bb, (uint32_t)v);
}

int
wr_i16(struct ByteBuf *bb, int16_t v)
{
	return wr_u16(bb, (uint16_t)v);
}

int
wr_f32(struct ByteBuf *bb, float v)
{
	uint32_t u;

	memcpy(&u, &v, 4);
	return wr_u32(bb, u);
}

int
wr_str_a(struct ByteBuf *bb, const char *s)
{
	size_t len, off;
	uint32_t cps[256];
	uint8_t cnt;
	size_t i;

	if (s == NULL)
		s = "";
	len = strlen(s);

	cnt = 0;
	off = 0;
	/*
	 * The exe's writeString rejects any wstring whose length is
	 * >= 0xff (FUN_14004d390 / AC2 FUN_143461160 guard on
	 * length < 0xff), so the real accepted maximum is 254
	 * codepoints.  Stop at 254 to stay inside that ceiling.
	 */
	while (off < len && cnt < 254) {
		uint32_t cp;
		size_t n;

		n = utf8_decode(s + off, len - off, &cp);
		if (n == 0)
			break;
		/*
		 * The exe's Format-A reader keeps only the low 16 bits
		 * of each codepoint, so a non-BMP value would decode to
		 * the wrong glyph.  Clamp to U+FFFD like wr_str_b.
		 */
		if (cp >= 0x10000)
			cp = 0xFFFD;
		cps[cnt++] = cp;
		off += n;
	}

	if (wr_u8(bb, cnt) < 0)
		return -1;
	for (i = 0; i < cnt; i++)
		if (wr_u32(bb, cps[i]) < 0)
			return -1;
	return 0;
}

int
wr_str_b(struct ByteBuf *bb, const char *s)
{
	size_t len, off, units;
	uint16_t buf[1024];

	if (s == NULL)
		s = "";
	len = strlen(s);

	units = 0;
	off = 0;
	while (off < len && units < 1024) {
		uint32_t cp;
		size_t n;

		n = utf8_decode(s + off, len - off, &cp);
		if (n == 0)
			break;
		off += n;
		if (cp >= 0x10000) {
			/* Non-BMP -> replace with U+FFFD; the protocol
			 * does not appear to use surrogate pairs. */
			cp = 0xFFFD;
		}
		buf[units++] = (uint16_t)cp;
	}

	if (wr_u16(bb, (uint16_t)units) < 0)
		return -1;
	for (size_t i = 0; i < units; i++)
		if (wr_u16(bb, buf[i]) < 0)
			return -1;
	return 0;
}

int
wr_str_raw(struct ByteBuf *bb, const char *s)
{
	size_t len;

	if (s == NULL)
		s = "";
	len = strlen(s);
	/*
	 * exe FUN_14004d240 writes the u16 length + body only when the byte
	 * length is < 0xffff; at 0xffff or above it logs an error and writes
	 * nothing.  Mirror that guard (0xffff excluded).  Unreachable in
	 * practice: no kson/raw field approaches 64 KB.
	 */
	if (len >= 0xFFFF)
		return 0;
	if (wr_u16(bb, (uint16_t)len) < 0)
		return -1;
	if (len > 0 && bb_append(bb, s, len) < 0)
		return -1;
	return 0;
}

void
utf8_copy(char *dst, size_t dstsz, const char *src)
{
	size_t n;

	if (src == NULL || dstsz == 0)
		return;
	n = strlen(src);
	if (n >= dstsz) {
		n = dstsz - 1;
		/* src[n] is the first byte left out: back off to its lead. */
		while (n > 0 && ((unsigned char)src[n] & 0xc0) == 0x80)
			n--;
	}
	memcpy(dst, src, n);
	dst[n] = '\0';
}

int
dbl_to_int(double v)
{
	if (isnan(v))
		return 0;
	if (v >= (double)INT_MAX)
		return INT_MAX;
	if (v <= (double)INT_MIN)
		return INT_MIN;
	return (int)v;
}

uint32_t
dbl_to_u32(double v)
{
	if (isnan(v) || v <= 0.0)
		return 0;
	if (v >= (double)UINT32_MAX)
		return UINT32_MAX;
	return (uint32_t)v;
}
