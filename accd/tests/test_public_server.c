/*
 * The restrictions of a public server apply only to a server that is
 * listed in the lobby without a join password. A listed server with a
 * password, a competition server and an unlisted one keep their own
 * settings.
 */

#define _POSIX_C_SOURCE 200809L

#include <sys/socket.h>

#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "config.h"
#include "lobby.h"
#include "state.h"

/* Defined in main.c, which the unit tests do not link. */
volatile sig_atomic_t g_stop;

static const char *files[] = {
	"configuration.json", "settings.json", "event.json",
	"eventRules.json", "assistRules.json", "entrylist.json"
};
static char dir[] = "tests/public.XXXXXX";
static int failed;

static void
put(const char *name, const char *text)
{
	char path[128];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if ((f = fopen(path, "w")) == NULL) {
		perror(path);
		exit(1);
	}
	fputs(text, f);
	fclose(f);
}

/*
 * The slot count and the length of the password come after the track in
 * the registration message.
 */
static void
check_registration(struct Server *s)
{
	unsigned char buf[1024];
	size_t n = 0, i, len = strlen(s->password);
	ssize_t r;
	int fd[2];

	/* The lobby counts characters, not bytes. */
	if (strcmp(s->password, "\xc3\xa9t\xc3\xa9") == 0)
		len = 3;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == -1) {
		perror("socketpair");
		exit(1);
	}
	s->lobby.fd = fd[0];
	s->lobby.state = LOBBY_CONNECTING;
	lobby_handle_io(&s->lobby, s, POLLOUT);
	lobby_shutdown(&s->lobby);
	while (n < sizeof(buf) &&
	    (r = read(fd[1], buf + n, sizeof(buf) - n)) > 0)
		n += (size_t)r;
	close(fd[1]);
	for (i = 0; i + 8 <= n; i++)
		if (memcmp(buf + i, "misano", 6) == 0)
			break;
	if (i + 8 > n || buf[i + 6] != s->max_car_slots ||
	    buf[i + 7] != len) {
		fprintf(stderr, "FAIL: lobby told %d slots, password length "
		    "%d\n", i + 8 > n ? -1 : buf[i + 6],
		    i + 8 > n ? -1 : buf[i + 7]);
		failed = 1;
	}
}

static void
check(int listed, const char *password, int cp, int public)
{
	char buf[512];
	struct Server *s;

	snprintf(buf, sizeof(buf), "{ \"tcpPort\": 9232, \"udpPort\": 9231, "
	    "\"maxConnections\": 40, \"registerToLobby\": %d }", listed);
	put("configuration.json", buf);
	snprintf(buf, sizeof(buf), "{ \"password\": \"%s\", "
	    "\"isCPServer\": %d, \"maxCarSlots\": 28, \"allowAutoDQ\": 0, "
	    "\"dumpEntryList\": 1, \"formationLapType\": 1, "
	    "\"shortFormationLap\": 0 }", password, cp);
	put("settings.json", buf);

	if ((s = calloc(1, sizeof(*s))) == NULL) {
		perror("calloc");
		exit(1);
	}
	server_init(s);
	if (config_load(s, dir) != 0) {
		fprintf(stderr, "FAIL: config not loaded\n");
		exit(1);
	}
	if (server_is_public(s) != public ||
	    s->max_car_slots != (public ? 10 : 28) ||
	    s->pre_race_waiting_s != (public ? 80 : 10) ||
	    s->force_entry_list != !public ||
	    s->allow_auto_dq != public ||
	    s->dump_entry_list != !public ||
	    s->mandatory_pit_count != (public ? 0 : 1) ||
	    s->assist.disable_autosteer != !public ||
	    s->assist.disable_ideal_line != 0 ||
	    s->formation_lap_type != (public ? 3 : 1) ||
	    s->short_formation_lap != public) {
		fprintf(stderr, "FAIL: listed %d password '%s' cp %d: "
		    "public %d slots %d wait %u forced list %d auto dq %d "
		    "dump %d pit stops %d autosteer off %d line off %d "
		    "formation %d short %d\n", listed,
		    password, cp, server_is_public(s), s->max_car_slots,
		    (unsigned)s->pre_race_waiting_s, (int)s->force_entry_list,
		    (int)s->allow_auto_dq, (int)s->dump_entry_list,
		    (int)s->mandatory_pit_count,
		    (int)s->assist.disable_autosteer,
		    (int)s->assist.disable_ideal_line,
		    (int)s->formation_lap_type, (int)s->short_formation_lap);
		failed = 1;
	}
	check_registration(s);
	server_free(s);
	free(s);
}

int
main(void)
{
	char path[128];
	size_t i;

	if (mkdtemp(dir) == NULL) {
		perror(dir);
		return 1;
	}
	put("event.json", "{ \"track\": \"misano\", "
	    "\"preRaceWaitingTimeSeconds\": 10, \"sessions\": ["
	    "{ \"sessionType\": \"P\", \"sessionDurationMinutes\": 10 },"
	    "{ \"sessionType\": \"R\", \"sessionDurationMinutes\": 20 } ] }");
	put("eventRules.json", "{ \"mandatoryPitstopCount\": 1 }");
	/* Everything above 0 is true, also what does not fit in a byte. */
	put("assistRules.json", "{ \"disableAutosteer\": 256, "
	    "\"disableIdealLine\": -1 }");
	put("entrylist.json", "{ \"forceEntryList\": 1, \"entries\": [ {"
	    " \"drivers\": [ { \"playerID\": \"S76561199000000001\" } ],"
	    " \"raceNumber\": 1 } ] }");

	check(1, "", 0, 1);
	check(1, "secret", 0, 0);
	check(1, "\xc3\xa9t\xc3\xa9", 0, 0);
	check(1, "", 1, 0);
	check(0, "", 0, 0);

	for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
		(void)unlink(path);
	}
	if (rmdir(dir) == -1)
		perror(dir);
	if (failed)
		return 1;
	printf("PASS: only an open lobby server is held to the public rules\n");
	return 0;
}
