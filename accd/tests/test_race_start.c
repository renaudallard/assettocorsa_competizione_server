/*
 * With a formationLapType other than 3, shortFormationLap decides where
 * the formation zone starts. The race length only matters in an event
 * that the lobby sends to a competition server.
 *
 * The first car of the grid starts the race, wherever the others are.
 *
 * Only a full formation lap with formationLapType 0 makes a car drive
 * through 0.6-0.7 of the lap before it can start the race. A car that
 * did not by the time the race is green loses its first sector.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/socket.h>

#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "chat.h"
#include "handlers.h"
#include "handshake.h"
#include "io.h"
#include "lobby.h"
#include "msg.h"
#include "prim.h"
#include "session.h"
#include "state.h"
#include "tick.h"

#include "join.h"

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
	/* The weekend reset must not find a folder to write to. */
	snprintf(s->cfg_dir, sizeof(s->cfg_dir), "/nonexistent");
	snprintf(s->track, sizeof(s->track), "brands_hatch");
	track_zones_apply(s);
	s->max_connections = 4;
	s->max_car_slots = 4;
	s->unsafe_rejoin = 1;		/* let drivers join a race */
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
	(void)wr_str_raw(&b, "zandvoort_2019");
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
	expect(s->formation_trigger_start < 0.70f,
	    "start zone of the track in the event");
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

/* Put a car at a track position and run the server once. */
static void
place(struct Server *s, struct Conn *c, float pos)
{
	struct CarEntry *car = &s->cars[c->car_id];

	car->rt.has_data = 1;
	memcpy(&car->rt.scalar_44, &pos, sizeof(pos));
	tick_run(s);
}

/* Roll a car from one track position to another. */
static void
drive(struct Server *s, struct Conn *c, float from, float to)
{
	float pos;

	for (pos = from; pos < to; pos += 0.01f)
		place(s, c, pos);
}

/* Report sector 1 and tell whether the server recorded it. */
static int
sector_counts(struct Server *s, struct Conn *c)
{
	struct ByteBuf b;

	bb_init(&b);
	(void)wr_u8(&b, 0x20);
	(void)wr_i32(&b, 30000);	/* sector time */
	(void)wr_u8(&b, 0);		/* sector index */
	(void)wr_i32(&b, 90000);	/* client clock */
	(void)wr_u16(&b, 0);		/* lap flags */
	(void)h_sector_split_bulk(s, c, b.data, b.wpos);
	bb_free(&b);
	return s->cars[c->car_id].race.last_split_id == 1;
}

static void
set_green_time(struct Server *s, int64_t from_now)
{
	int i;

	s->session.formation_ended = 1;
	s->session.green_fired = 1;
	for (i = 0; i < 7; i++)
		s->session.ts[i] = mono_ms() - 10000;
	s->session.ts[3] = (uint64_t)((int64_t)mono_ms() + from_now);
	for (i = 4; i < 7; i++)
		s->session.ts[i] = mono_ms() + 600000;
}

static void
test_start(void)
{
	struct Server *s;
	struct Conn *a, *b;
	int fa, fb;

	/* A short lap starts at 0.84 on this track, past the middle. */
	s = new_race(0, 1);
	a = join(s, "S76561199000000001", &fa);
	drive(s, a, 0.84f, 0.99f);
	expect(s->session.green_fired, "type 0, short lap, first approach");
	free_server(s);
	close(fa);

	s = new_race(0, 0);
	a = join(s, "S76561199000000001", &fa);
	place(s, a, 0.58f);
	place(s, a, 0.98f);
	expect(!s->session.green_fired, "type 0, full lap, middle not seen");
	place(s, a, 0.65f);
	place(s, a, 0.98f);
	expect(s->session.green_fired, "type 0, full lap, middle seen");
	free_server(s);
	close(fa);

	/* The only driver joined when the start was already under way. */
	s = new_race(3, 1);
	a = join(s, "S76561199000000001", &fa);
	b = join(s, "S76561199000000002", &fb);
	conn_drop(s, a);
	s->cars[b->car_id].race.on_track = 1;
	s->session.green_trigger = 0.98f;
	drive(s, b, 0.84f, 0.99f);
	expect(s->session.green_fired, "type 3, driver who joined late");
	free_server(s);
	close(fa);
	close(fb);
}

/* The lead car according to the &formation command, or NULL. */
static const char *
lead_car(struct Server *s, struct Conn *c, int fd)
{
	static char text[8192];
	char buf[4096], *lead, *start;
	size_t n = 0;
	ssize_t i, got;

	while (read(fd, buf, sizeof(buf)) > 0)
		continue;
	(void)chat_process(s, c, "&formation");
	/* A character has 4 bytes there, drop those that are 0. */
	while ((got = read(fd, buf, sizeof(buf))) > 0)
		for (i = 0; i < got && n < sizeof(text) - 1; i++)
			if (buf[i] != '\0')
				text[n++] = buf[i];
	text[n] = '\0';
	if ((lead = strstr(text, ":lead")) == NULL)
		return NULL;
	*lead = '\0';
	return (start = strrchr(text, ' ')) != NULL ? start + 1 : NULL;
}

/*
 * A full formation lap with the second car of the grid ahead of the first
 * one. At the line the clients report the formation lap as a lap of -1 ms.
 */
static void
test_pole_behind(uint8_t formation_type)
{
	struct Server *s = new_race(formation_type, 0);
	struct Conn *c[2];
	float pos[2] = { 0.05f, 0.15f };
	const char *lead;
	int fd[2], i;

	c[0] = join(s, "S76561199000000001", &fd[0]);
	c[1] = join(s, "S76561199000000002", &fd[1]);
	tick_run(s);
	for (i = 0; i < 2; i++)
		s->cars[c[i]->car_id].race.on_track = 1;
	s->session.green_trigger = 0.98f;
	while (pos[0] < 0.955f) {
		for (i = 0; i < 2; i++) {
			struct ByteBuf b;

			pos[i] += 0.01f;
			if (pos[i] >= 0.33f && pos[i] < 0.34f)
				(void)sector_counts(s, c[i]);
			if (pos[i] >= 1.0f) {
				pos[i] -= 1.0f;
				bb_init(&b);
				(void)wr_u8(&b, 0x21);
				(void)wr_i32(&b, -1);		/* lap time */
				(void)wr_i32(&b, 180000);	/* client clock */
				(void)wr_u8(&b, 0);
				(void)wr_u16(&b, 0);		/* lap flags */
				(void)wr_u8(&b, 0);
				(void)h_sector_split_single(s, c[i], b.data,
				    b.wpos);
				bb_free(&b);
			}
			place(s, c[i], pos[i]);
		}
		expect(!s->session.green_fired,
		    "race started before the first car of the grid got there");
	}
	expect(s->cars[c[1]->car_id].race.lap_count == 1,
	    "formation lap not counted");
	lead = lead_car(s, c[1], fd[1]);
	expect(lead != NULL && strcmp(lead, "#1001") == 0,
	    "&formation does not name the first car of the grid");
	place(s, c[0], 0.985f);
	expect(s->session.green_fired,
	    "race not started by the first car of the grid");
	free_server(s);
	close(fd[0]);
	close(fd[1]);
}

static void
test_first_sector(void)
{
	struct Server *s = new_race(0, 0);
	struct Conn *a, *b, *c, *d;
	int fa, fb, fc, fd;

	a = join(s, "S76561199000000001", &fa);
	b = join(s, "S76561199000000002", &fb);
	c = join(s, "S76561199000000003", &fc);
	expect(!sector_counts(s, a), "sector 1 before the middle of the lap");
	expect(sector_counts(s, a), "the next sector 1");
	conn_drop(s, c);
	close(fc);

	/* The start lights are on: the lap can still be completed. */
	set_green_time(s, 5000);
	place(s, b, 0.65f);
	expect(sector_counts(s, b), "middle of the lap during the lights");

	/* Green: whoever joins now has no formation lap to do. */
	set_green_time(s, -1000);
	c = join(s, "S76561199000000003", &fc);
	expect(sector_counts(s, c), "a driver who comes back after green");
	d = join(s, "S76561199000000004", &fd);
	expect(sector_counts(s, d), "a driver who joins after green");
	free_server(s);
	close(fa);
	close(fb);
	close(fc);
	close(fd);
}

int
main(void)
{
	test_short_formation();
	test_event();
	test_start();
	test_pole_behind(3);
	test_pole_behind(4);
	test_first_sector();
	if (failed)
		return 1;
	printf("PASS: the race starts when the formation lap is done\n");
	return 0;
}
