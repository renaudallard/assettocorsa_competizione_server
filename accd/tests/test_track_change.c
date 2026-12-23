/*
 * The start zones, the number of cars that may join and the lobby entry of
 * a server depend on the track. They follow when the track of a running
 * server changes.
 */

#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chat.h"
#include "lobby.h"
#include "session.h"
#include "state.h"
#include "tick.h"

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

/* A public server that the lobby knows. */
static struct Server *
new_server(void)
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
	s->register_to_lobby = 1;
	s->lobby.state = LOBBY_REGISTERED;
	s->max_connections = 30;
	s->max_car_slots = 30;
	s->formation_lap_type = 3;
	s->session_count = 1;
	s->sessions[0].session_type = 10;
	s->sessions[0].duration_min = 10;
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
formation_ends(struct Server *s, float pos)
{
	session_start(s);
	(void)session_advance_race_triggers(s, pos);
	return s->session.formation_ended;
}

/* The zone starts at 0.73 at Brands Hatch and at 0.69 at Zandvoort. */
static void
test_admin(void)
{
	struct Server *s;
	char reply[128];

	s = new_server();
	expect(!formation_ends(s, 0.70f), "start zone of the first track");
	expect(server_car_slots(s) == 30, "car slots of the first track");
	(void)chat_do_track(s, "no_such_track", reply, sizeof(reply));
	lobby_tick(&s->lobby, s);
	expect(s->lobby.state == LOBBY_REGISTERED && server_car_slots(s) == 30,
	    "unknown track");

	(void)chat_do_track(s, "zandvoort", reply, sizeof(reply));
	expect(formation_ends(s, 0.70f), "start zone of the new track");
	expect(server_car_slots(s) == 25, "car slots of the new track");
	lobby_tick(&s->lobby, s);
	expect(s->lobby.state == LOBBY_BACKOFF,
	    "server stays in the lobby with the old track");

	(void)chat_do_track(s, "brands_hatch", reply, sizeof(reply));
	expect(server_car_slots(s) == 30, "car slots back on a larger track");
	free_server(s);
}

/* The last driver left and the server picks a random track. */
static void
test_random(void)
{
	struct Server *s = new_server();

	s->randomize_track_when_empty = 1;
	session_start(s);
	s->session.phase = PHASE_PRE_SESSION;
	tick_run(s);
	lobby_tick(&s->lobby, s);
	expect(s->lobby.state == LOBBY_BACKOFF,
	    "server stays in the lobby after a random track");
	free_server(s);
}

int
main(void)
{
	test_admin();
	test_random();
	if (failed)
		return 1;
	printf("PASS: zones, car slots and lobby entry follow the track\n");
	return 0;
}
