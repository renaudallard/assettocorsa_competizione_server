/*
 * With a formationLapType other than 3, shortFormationLap decides where
 * the formation zone starts. The race length only matters in an event
 * that the lobby sends to a competition server.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/socket.h>

#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "io.h"
#include "lobby.h"
#include "prim.h"
#include "session.h"
#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static int failed;

static void
expect(int cond, const char *what)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", what);
		failed = 1;
	}
}

static struct Server *
new_race(uint8_t formation_type, uint8_t short_lap)
{
	struct Server *s;

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		exit(1);
	}
	server_init(s);
	snprintf(s->track, sizeof(s->track), "brands_hatch");
	track_zones_apply(s);
	s->max_connections = 4;
	s->max_car_slots = 4;
	s->formation_lap_type = formation_type;
	s->short_formation_lap = short_lap;
	s->pre_race_waiting_s = 0;
	s->session_count = 1;
	s->sessions[0].session_type = 10;
	s->sessions[0].duration_min = 60;
	session_reset(s, 0);
	return s;
}

static void
free_server(struct Server *s)
{
	server_free(s);
	free(s);
}

/* Does the formation lap end with the leader at this track position? */
static int
formation_ends(uint8_t formation_type, uint8_t short_lap, float pos)
{
	struct Server *s = new_race(formation_type, short_lap);
	int ended;

	session_start(s);
	(void)session_advance_race_triggers(s, pos);
	ended = s->session.formation_ended;
	free_server(s);
	return ended;
}

static void
test_short_formation(void)
{
	/* The zone starts at 0.73 of the lap, a short lap moves it to
	 * 0.23 and a full lap to 0.57. */
	expect(formation_ends(1, 1, 0.30f), "short lap, early zone");
	expect(!formation_ends(1, 1, 0.20f), "short lap, before the zone");
	expect(formation_ends(1, 0, 0.60f), "full lap, late zone");
	expect(!formation_ends(1, 0, 0.30f), "full lap, before the zone");
	expect(formation_ends(3, 1, 0.75f) && formation_ends(3, 0, 0.75f),
	    "type 3, fixed zone");
	expect(!formation_ends(3, 1, 0.60f) && !formation_ends(3, 0, 0.60f),
	    "type 3, before the fixed zone");
}

/* Is the lap short after the lobby sent an event with a race this long? */
static int
event_is_short(uint16_t race_minutes)
{
	static const unsigned char zero[20];
	struct Server *s = new_race(1, 1);
	struct ByteBuf b, frame;
	int is_short, sv[2];

	bb_init(&b);
	bb_init(&frame);
	(void)wr_u8(&b, 0xf3);
	(void)wr_str_raw(&b, "cup");
	(void)wr_u16(&b, 0);			/* two flags */
	(void)wr_str_raw(&b, "brands_hatch");
	(void)bb_append(&b, zero, 12);		/* not used */
	(void)wr_u8(&b, 1);			/* sessions */
	(void)wr_u8(&b, 10);
	(void)wr_u16(&b, 0);
	(void)wr_str_raw(&b, "Race");
	(void)wr_u16(&b, race_minutes);
	(void)bb_append(&b, zero, 20);		/* not used */
	(void)wr_u16(&b, 0);			/* no entry list */
	(void)wr_u16(&frame, (uint16_t)b.wpos);
	(void)bb_append(&frame, b.data, b.wpos);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1 ||
	    write(sv[1], frame.data, frame.wpos) != (ssize_t)frame.wpos) {
		perror("event");
		exit(1);
	}
	bb_free(&b);
	bb_free(&frame);
	s->lobby.fd = sv[0];
	s->lobby.state = LOBBY_REGISTERED;
	s->short_formation_lap = 2;		/* must be set by the event */
	lobby_handle_io(&s->lobby, s, POLLIN);
	is_short = s->short_formation_lap;
	free_server(s);
	close(sv[1]);
	return is_short;
}

static void
test_event(void)
{
	expect(event_is_short(41) == 1, "event with a race of 41 minutes");
	expect(event_is_short(42) == 0, "event with a race of 42 minutes");
}

int
main(void)
{
	test_short_formation();
	test_event();
	if (failed)
		return 1;
	printf("PASS: the race starts when the formation lap is done\n");
	return 0;
}
