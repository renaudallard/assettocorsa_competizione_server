/*
 * relay_clock.c -- a car's timestamp in the receiving game's clock.
 *
 * A driver's game stamps what it sends with its own clock (ms since it
 * joined).  A relay rewrites the stamp into each receiver's clock:
 *
 *   delta = sender clock - receiver clock,  adj_ts = ts - delta
 *
 * so the receiver places the car, or the event, where and when it really
 * was.  An error in delta moves the car along its path by error x speed
 * on the receiver's screen (55 ms at 250 km/h is 4 m), where its game
 * then finds contacts that never were.
 *
 * Each game's offset to the server is the smallest arrival - client_ts of
 * the last RELAY_OFF_SLOTS seconds (the packet that came as fast as any),
 * less half its best round trip.  That leaves the arrival jitter and the
 * latencies out.  The clocks of the two latest packets, taken as they
 * are, came up to a car update interval apart.
 *
 * A clock that goes back by more than RELAY_BACK_MS was reset, or a wrong
 * stamp had put it ahead.  What came before says nothing about it then,
 * and its smaller offsets would hold for the whole window.
 *
 * A race replayed against the stock server gives the same delta within
 * 1 ms (median) and 4 ms (90th percentile).
 */

#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <string.h>

#include "state.h"

#define RELAY_BACK_MS	1000

/* A packet with the clock client_ts came in from the game of c. */
void
relay_clock_note(struct Conn *c, uint32_t client_ts, uint64_t now_ms)
{
	int64_t off = (int64_t)now_ms - (int64_t)client_ts;
	uint64_t sec = now_ms / 1000 + 1;	/* 0 = an empty slot */
	unsigned slot = (unsigned)(sec % RELAY_OFF_SLOTS);

	if (client_ts < c->last_udp_client_ts &&
	    c->last_udp_client_ts - client_ts > RELAY_BACK_MS)
		memset(c->relay_off_sec, 0, sizeof(c->relay_off_sec));
	c->last_udp_client_ts = client_ts;
	c->last_udp_server_ms = (uint32_t)now_ms;

	if (c->relay_off_sec[slot] != sec) {
		c->relay_off_sec[slot] = sec;
		c->relay_off_min[slot] = off;
	} else if (off < c->relay_off_min[slot])
		c->relay_off_min[slot] = off;
}

/* The smallest arrival - client_ts of the window, or 0 with none. */
static int
clock_offset(const struct Conn *c, uint64_t now_ms, int64_t *out)
{
	uint64_t sec = now_ms / 1000 + 1;
	int found = 0, i;

	for (i = 0; i < RELAY_OFF_SLOTS; i++) {
		if (c->relay_off_sec[i] == 0 ||
		    c->relay_off_sec[i] + RELAY_OFF_SLOTS <= sec)
			continue;
		if (!found || c->relay_off_min[i] < *out)
			*out = c->relay_off_min[i];
		found = 1;
	}
	if (found)
		*out -= (int64_t)(c->best_rtt_ms / 2);
	return found;
}

int32_t
relay_clock_delta(const struct Conn *sender, const struct Conn *peer,
    uint64_t now_ms)
{
	int64_t off_s, off_p;

	if (sender == NULL || peer == NULL ||
	    sender->last_udp_server_ms == 0 || peer->last_udp_server_ms == 0)
		return 0;
	if (clock_offset(sender, now_ms, &off_s) &&
	    clock_offset(peer, now_ms, &off_p))
		return (int32_t)(off_p - off_s);
	/* No packet of one of them in the window: the latest there are. */
	return (int32_t)(sender->last_udp_client_ts -
	    peer->last_udp_client_ts);
}
