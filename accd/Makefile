# accd -- ACC dedicated server reimplementation
#
# Portable Makefile.  Works with both BSD make and GNU make.
# iconv detection is automatic: /usr/local paths are always
# searched, and -liconv is linked when iconv is not in libc.

PROG =		accd

OBJS =		main.o \
		bans.o \
		bcast.o \
		chat.o \
		config.o \
		console.o \
		dispatch.o \
		entrylist.o \
		handlers.o \
		handshake.o \
		io.o \
		json.o \
		lan.o \
		lobby.o \
		log.o \
		monitor.o \
		net.o \
		pb.o \
		penalty.o \
		prim.o \
		ratings.o \
		relay_clock.o \
		results.o \
		sandbox.o \
		session.o \
		smpr.o \
		state.o \
		tick.o \
		weather.o

# Read the project VERSION file and bake it into the binary as
# ACCD_VERSION_STR.  Prefers ./VERSION (deployed-flat layout, where
# the deploy script copies VERSION next to the Makefile) over
# ../VERSION (source-tree layout, where VERSION is at the project
# root) so a stale parent-dir VERSION on a target host can't
# shadow the freshly-shipped one.  Falls back to "dev".  The `!=`
# shell-expansion syntax is supported by both BSD make and GNU
# make >= 4.0.
ACCD_VERSION !=	(cat VERSION 2>/dev/null || cat ../VERSION 2>/dev/null \
		    || echo dev) | tr -d '[:space:]'

# Internal flags always applied.  User-supplied CFLAGS / LDFLAGS
# / LIBS are appended after these so platform-specific paths can
# override without losing the compiler warnings.
#
# Hardening flags (all probed for compiler support before use; see
# the probe block in the ${PROG} recipe so older toolchains still
# build cleanly even if a flag is missing):
#   -D_FORTIFY_SOURCE=2     glibc/musl/OpenBSD runtime checks on
#                           memcpy/strcpy/printf-family inputs
#   -fstack-protector-strong  per-frame canary on functions with any
#                             buffer/local-address-taken
#   -Wformat -Wformat-security  reject non-literal printf format args
#   -Wnull-dereference        catch missing NULL checks (gcc 6+)
#   -fPIE / -pie              build a position-independent executable
#                             so the loader can ASLR the text segment
#   -Wl,-z,relro,-z,now        full RELRO + BIND_NOW (read-only GOT)
#   -Wl,-z,noexecstack         non-executable stack
ACCD_CFLAGS =	-std=c99 -Wall -Wextra -Wpedantic -O2 -g \
		-D_FORTIFY_SOURCE=2 -fstack-protector-strong \
		-Wformat -Wformat-security -Wnull-dereference \
		-fPIE \
		-DACCD_VERSION_STR='"${ACCD_VERSION}"' \
		-I/usr/local/include
ACCD_LDFLAGS =	-L/usr/local/lib -pie \
		-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack
ACCD_LIBS =	-lm

# Optional libraries, probed with the same flags as the real link:
# libiconv when iconv is not in libc, libbsd for arc4random_uniform
# and libseccomp when present. Expands to a shell command printing
# the flags, shared by the accd link and the unit tests. The include
# lines are written as \043 because a literal # would start a make
# comment; the trailing true keeps sh -e happy when the last probe
# fails.
ACCD_PROBE =	${CC} ${ACCD_CFLAGS} ${CFLAGS} ${ACCD_LDFLAGS} ${LDFLAGS} \
		-x c - -o /dev/null
ACCD_OPTLIBS =	printf '\043include <iconv.h>\nint main(){iconv_t c=iconv_open("","");iconv_close(c);return 0;}\n' \
		    | ${ACCD_PROBE} 2>/dev/null || echo -liconv; \
		printf '\043include <bsd/stdlib.h>\nint main(){arc4random_uniform(1);return 0;}\n' \
		    | ${ACCD_PROBE} -lbsd 2>/dev/null && echo -lbsd; \
		printf '\043include <seccomp.h>\nint main(){scmp_filter_ctx c=seccomp_init(0);seccomp_release(c);return 0;}\n' \
		    | ${ACCD_PROBE} -lseccomp 2>/dev/null && echo -lseccomp; \
		true

all: ${PROG}

${PROG}: ${OBJS}
	@OPTLIBS=$$(${ACCD_OPTLIBS}); \
	echo ${CC} ${ACCD_LDFLAGS} ${LDFLAGS} -o ${PROG} ${OBJS} ${ACCD_LIBS} $$OPTLIBS ${LIBS}; \
	${CC} ${ACCD_LDFLAGS} ${LDFLAGS} -o ${PROG} ${OBJS} ${ACCD_LIBS} $$OPTLIBS ${LIBS}

# main.o embeds ACCD_VERSION_STR via -DACCD_VERSION_STR=... defined
# in ACCD_CFLAGS at make-invocation time, so it has to rebuild when
# the VERSION file changes.  Without the dependency below an
# incremental build after a bump keeps the old string: the build runs
# clean, nothing looks wrong, and the binary reports a version that no
# longer matches the tree (caught 2026-09-19, accd -V still said
# 0.3.263 after the bump to 0.3.264).
#
# Resolve the same two layouts ACCD_VERSION reads, preferring ./VERSION
# over ../VERSION, and expand to nothing when neither is present so
# make is never asked for a file it has no rule to build.
ACCD_VERSION_FILE != (ls VERSION 2>/dev/null || ls ../VERSION 2>/dev/null \
		    || echo) | head -1

main.o: ${ACCD_VERSION_FILE}

# Header dependencies below were generated with `cc -MM *.c` so a
# touch on any transitively-included header forces every dependent
# .o to rebuild.  After changing a #include in any .c or .h, run
# `make depend` and replace the block between the sentinel comments
# with the printed output.  The previous manual list was incomplete
# (e.g. nothing listed lobby.h even though state.h includes it),
# which let stale .o files survive a struct change in lobby.h and
# crashed accd at run time with a corrupted layout.

.SUFFIXES: .c .o
.c.o:
	${CC} ${ACCD_CFLAGS} ${CFLAGS} -c $<

# Print regenerated header-dep rules to stdout.  Copy the output over
# the block between '# --- header deps begin ---' and '# --- header
# deps end ---' below.  Print-only (not in-place edit) to keep the
# recipe portable across BSD/GNU make and to avoid awk/sed having to
# match its own sentinel markers in this same file.
depend:
	@for c in ${OBJS:.o=.c}; do \
	    ${CC} -MM ${ACCD_CFLAGS} ${CFLAGS} $$c || exit 1; \
	done

# --- header deps begin ---
main.o: main.c bans.h state.h io.h lobby.h msg.h ratings.h config.h \
 console.h dispatch.h bcast.h chat.h lan.h log.h net.h sandbox.h tick.h
bans.o: bans.c bans.h state.h io.h lobby.h msg.h log.h
bcast.o: bcast.c bcast.h state.h io.h lobby.h msg.h log.h
chat.o: chat.c bans.h state.h io.h lobby.h msg.h bcast.h chat.h \
 entrylist.h handlers.h handshake.h log.h penalty.h prim.h session.h \
 weather.h
config.o: config.c config.h state.h io.h lobby.h msg.h entrylist.h json.h \
 log.h prim.h weather.h
console.o: console.c chat.h state.h io.h lobby.h msg.h console.h log.h \
 penalty.h session.h
dispatch.o: dispatch.c bcast.h state.h io.h lobby.h msg.h dispatch.h \
 handlers.h handshake.h log.h prim.h smpr.h tick.h
entrylist.o: entrylist.c entrylist.h state.h io.h lobby.h msg.h json.h \
 log.h prim.h results.h
handlers.o: handlers.c bcast.h state.h io.h lobby.h msg.h chat.h \
 handlers.h handshake.h log.h penalty.h prim.h ratings.h results.h \
 session.h tick.h
handshake.o: handshake.c bcast.h state.h io.h lobby.h msg.h ratings.h \
 bans.h entrylist.h handlers.h handshake.h log.h penalty.h prim.h \
 session.h smpr.h tick.h weather.h
io.o: io.c io.h log.h
json.o: json.c json.h
lan.o: lan.c io.h lan.h state.h lobby.h msg.h log.h prim.h
lobby.o: lobby.c bans.h state.h io.h lobby.h msg.h bcast.h chat.h log.h \
 penalty.h prim.h session.h
log.o: log.c log.h
monitor.o: monitor.c bcast.h state.h io.h lobby.h msg.h log.h monitor.h \
 pb.h penalty.h prim.h session.h
net.o: net.c log.h net.h
pb.o: pb.c io.h pb.h
penalty.o: penalty.c log.h penalty.h state.h io.h lobby.h msg.h session.h
prim.o: prim.c prim.h io.h
ratings.o: ratings.c io.h json.h log.h ratings.h state.h lobby.h msg.h
relay_clock.o: relay_clock.c state.h io.h lobby.h msg.h
results.o: results.c io.h log.h penalty.h state.h lobby.h msg.h results.h \
 session.h
sandbox.o: sandbox.c sandbox.h log.h
session.o: session.c bans.h state.h io.h lobby.h msg.h bcast.h chat.h \
 handshake.h log.h penalty.h prim.h results.h session.h smpr.h tick.h \
 weather.h
smpr.o: smpr.c bcast.h state.h io.h lobby.h msg.h log.h monitor.h pb.h \
 prim.h smpr.h
state.o: state.c bcast.h state.h io.h lobby.h msg.h ratings.h handlers.h \
 log.h prim.h results.h session.h smpr.h tick.h
tick.o: tick.c bcast.h state.h io.h lobby.h msg.h chat.h ratings.h \
 handshake.h log.h prim.h entrylist.h results.h session.h smpr.h tick.h \
 handlers.h weather.h
weather.o: weather.c io.h log.h msg.h prim.h state.h lobby.h weather.h
# --- header deps end ---

probe: probe.c
	${CC} ${ACCD_CFLAGS} ${CFLAGS} ${ACCD_LDFLAGS} ${LDFLAGS} -o probe probe.c

# Unit tests: each tests/<name>.c is linked against every object but
# main.o, with the same flags and libraries as accd itself.
UNITTESTS =	tests/test_bop \
		tests/test_car_reuse \
		tests/test_chat_sender \
		tests/test_client_rules \
		tests/test_disconnect_notify \
		tests/test_final_order \
		tests/test_first_lap \
		tests/test_grid \
		tests/test_latency_relay \
		tests/test_leaderboard \
		tests/test_lobby_session \
		tests/test_open_lap \
		tests/test_penalty_finish \
		tests/test_penalty_ladder \
		tests/test_penalty_queue \
		tests/test_public_server \
		tests/test_quali_overtime \
		tests/test_race_finish \
		tests/test_race_progress \
		tests/test_race_start \
		tests/test_relay_clock \
		tests/test_relay_events \
		tests/test_results_dump \
		tests/test_results_file \
		tests/test_session_advance \
		tests/test_standings \
		tests/test_track_change
TESTOBJS =	${OBJS:main.o=}
UNITTEST_LINK =	OPTLIBS=$$(${ACCD_OPTLIBS}); \
		${CC} ${ACCD_CFLAGS} ${CFLAGS} -I. ${ACCD_LDFLAGS} ${LDFLAGS} \
		    -o $@ $@.c ${TESTOBJS} ${ACCD_LIBS} $$OPTLIBS ${LIBS}

tests/test_bop: tests/test_bop.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_car_reuse: tests/test_car_reuse.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_chat_sender: tests/test_chat_sender.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_client_rules: tests/test_client_rules.c tests/join.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_disconnect_notify: tests/test_disconnect_notify.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_final_order: tests/test_final_order.c tests/board.h \
		tests/race.h tests/results_file.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_first_lap: tests/test_first_lap.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_grid: tests/test_grid.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_latency_relay: tests/test_latency_relay.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_leaderboard: tests/test_leaderboard.c tests/board.h tests/race.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_open_lap: tests/test_open_lap.c tests/race.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_penalty_finish: tests/test_penalty_finish.c tests/board.h \
		tests/race.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_penalty_ladder: tests/test_penalty_ladder.c tests/board.h \
		tests/race.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_lobby_session: tests/test_lobby_session.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_penalty_queue: tests/test_penalty_queue.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_public_server: tests/test_public_server.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_race_finish: tests/test_race_finish.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_race_progress: tests/test_race_progress.c tests/board.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_race_start: tests/test_race_start.c tests/join.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_quali_overtime: tests/test_quali_overtime.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_relay_clock: tests/test_relay_clock.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_relay_events: tests/test_relay_events.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_results_dump: tests/test_results_dump.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_results_file: tests/test_results_file.c tests/race.h \
		tests/results_file.h ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_session_advance: tests/test_session_advance.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_standings: tests/test_standings.c ${TESTOBJS}
	@${UNITTEST_LINK}

tests/test_track_change: tests/test_track_change.c ${TESTOBJS}
	@${UNITTEST_LINK}

# Smoke test: spin up accd with a synthetic config, send
# ACP_REQUEST_CONNECTION variants, verify:
#   - the 0x0b welcome trailer has the expected size and tail
#     sentinel (catches size drift of any write_* block in
#     handshake.c that would otherwise make the real ACC client
#     reject with "failed with value 13")
#   - the 0x0c reject reply carries the right code for the right
#     reason (wrong-version=7, wrong-password=6, accept=0x0b)
#   - fake_client.py walks the welcome trailer byte-by-byte (driver +
#     spectator) the way the AC2 client does, catching size drift in
#     any of the 11 sections to EOF (this is what flagged the 84 B
#     TrackConditions overrun the smoke test alone missed)
test: ${PROG} ${UNITTESTS}
	tests/test_bop
	tests/test_car_reuse
	tests/test_chat_sender
	tests/test_client_rules
	tests/test_disconnect_notify
	tests/test_final_order
	tests/test_first_lap
	tests/test_grid
	tests/test_latency_relay
	tests/test_leaderboard
	tests/test_open_lap
	tests/test_penalty_finish
	tests/test_penalty_ladder
	tests/test_lobby_session
	tests/test_penalty_queue
	tests/test_public_server
	tests/test_race_finish
	tests/test_race_progress
	tests/test_race_start
	tests/test_quali_overtime
	tests/test_relay_clock
	tests/test_relay_events
	tests/test_results_dump
	tests/test_results_file
	tests/test_session_advance
	tests/test_standings
	tests/test_track_change
	python3 tests/smoke_car_reuse.py
	python3 tests/smoke_chat_length.py
	python3 tests/smoke_admin_redaction.py
	python3 tests/smoke_contact_owner.py
	python3 tests/smoke_report_cooldown.py
	python3 tests/smoke_unauth_per_ip.py
	python3 tests/smoke_duplicate_handshake.py
	python3 tests/smoke_listed_number.py
	python3 tests/smoke_listed_cup.py
	python3 tests/smoke_listed_full.py
	python3 tests/smoke_online_count.py
	python3 tests/smoke_server_name.py
	python3 tests/smoke_kick_rehandshake.py
	python3 tests/smoke_empty_reset.py
	python3 tests/smoke_grid_rejoin.py
	python3 tests/smoke_handshake.py
	python3 tests/smoke_reject_codes.py
	python3 tests/smoke_shutdown_notice.py
	sh tests/integration/run_welcome_trailer_walk.sh

clean:
	rm -f ${PROG} ${OBJS} ${UNITTESTS} probe

PREFIX ?=	/usr/local
DESTDIR ?=
MANDIR ?=	${PREFIX}/share/man

install: ${PROG}
	install -d ${DESTDIR}${PREFIX}/bin
	install -m 755 ${PROG} ${DESTDIR}${PREFIX}/bin/${PROG}
	install -d ${DESTDIR}${MANDIR}/man1
	install -m 644 accd.1 ${DESTDIR}${MANDIR}/man1/accd.1

# OpenBSD service install — puts the rc.d wrapper under /etc/rc.d
# and (if missing) creates the /var/accd run-state directory owned
# by the _accd user.  The wrapper assumes the _accd user already
# exists (created by useradd / port install).  Run as root.
install-openbsd-service:
	install -m 555 openbsd/rc.d.accd ${DESTDIR}/etc/rc.d/accd
	test -d ${DESTDIR}/var/accd || install -d -o _accd -g _accd -m 750 \
	    ${DESTDIR}/var/accd

uninstall:
	rm -f ${DESTDIR}${PREFIX}/bin/${PROG}
	rm -f ${DESTDIR}${MANDIR}/man1/accd.1

.PHONY: all clean depend install install-openbsd-service uninstall probe test
