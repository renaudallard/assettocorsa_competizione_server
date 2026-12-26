<p align="center">
  <img src="logo.svg" alt="accd" width="640"/>
</p>

<p align="center">
  <a href="https://github.com/renaudallard/assettocorsa_competizione_server/releases/latest">
    <img src="https://img.shields.io/github/v/release/renaudallard/assettocorsa_competizione_server?label=version&style=flat-square" alt="Latest Release"/>
  </a>
  <a href="https://github.com/renaudallard/assettocorsa_competizione_server/actions">
    <img src="https://img.shields.io/github/actions/workflow/status/renaudallard/assettocorsa_competizione_server/autorelease.yml?style=flat-square&label=build" alt="Build Status"/>
  </a>
  <a href="https://github.com/renaudallard/assettocorsa_competizione_server/releases">
    <img src="https://img.shields.io/github/downloads/renaudallard/assettocorsa_competizione_server/total?style=flat-square&label=downloads" alt="Total Downloads"/>
  </a>
  <img src="https://img.shields.io/badge/lang-C99-blue?style=flat-square" alt="C99"/>
  <img src="https://img.shields.io/badge/platforms-Linux%20%7C%20OpenBSD%20%7C%20FreeBSD-green?style=flat-square" alt="Platforms"/>
  <a href="LICENSE">
    <img src="https://img.shields.io/badge/license-BSD--2--Clause-orange?style=flat-square" alt="License"/>
  </a>
</p>

<h1 align="center">accd</h1>
<p align="center">
  <b>ACC dedicated server, clean-room reimplementation</b><br/>
  An unmodified Assetto Corsa Competizione client connects and races,<br/>
  on Linux, OpenBSD, or FreeBSD — no Wine, no Kunos binaries.<br/>
  <br/>
  Plus a built-in <b>live telemetry feed</b> over the same TCP port:
  21 kunos-format stdout banners for log scrapers (accweb, custom
  tail scripts) and a protobuf side-channel
  (<code>ServerMonitor v1</code>) for dashboards, with a
  zero-dependency Python CLI client included.
</p>

---

## Contents

- [What works](#what-works)
- [Known limitations](#known-limitations)
- [Building](#building)
- [Running](#running)
  - [Configuration files](#configuration-files)
  - [Starting the server](#starting-the-server)
  - [Firewall / ports](#firewall--ports)
  - [Connecting from the ACC client](#connecting-from-the-acc-client)
  - [Admin console](#admin-console)
  - [Reading live state with smpr-inspect](#reading-live-state-with-smpr-inspect)
  - [Background service](#background-service)
  - [Quick smoke test](#quick-smoke-test)
- [Scope & legal posture](#scope--legal-posture)
- [Repository layout](#repository-layout)
- [Contributing](#contributing)
- [Acknowledgments](#acknowledgments)
- [License](#license)

---

## What works

### Connection & handshake

- **TCP framing** with variable-width length prefix; variable-length
  welcome trailer (`0x0b`) built section-for-section to match the
  Kunos layout byte-for-byte.  All 9 reject (`0x0c`) reasons wired
  with the correct sub/detail-a/detail-b tuple per code: 4 KICKED,
  5 BANNED, 6 PASSWORD, 7 VERSION_LO, 8 VERSION_HI, 9 FULL, 10
  CP_RATING, 11 BAD_CAR, 12 BAD_SESSION.
- **Post-accept welcome sequence** — `0x28` large state, `0x36`
  leaderboard, `0x37` weather, `0x4e` rating summary sent in the
  right order and cadence.  Per-connection time-base projection
  (`ts − server_now + client_ts + RTT/2`) for `0x28` schedule
  timestamps.
- **Quick reconnect** by Steam ID drops the old conn and reuses the
  car slot, so race state, grid position, and penalty queue survive
  a mid-race disconnect.  Works both while the old socket is still
  alive and after the inactive-peer sweep removes it.  Outside the
  entry list a driver must come back in the same car model to be
  recognized, as in the exe; another model joins as a new car.
- **A rejected handshake never drops a connected driver.**  The old
  connection with the same Steam ID is closed only once the new
  handshake has passed every join check (password, ban, kick,
  ratings, session, car group, entry list, car slots).  This departs
  from the exe on purpose: it closes the old connection as soon as it
  reads the Steam ID, which the client sends unverified, so anyone
  could knock a driver off by sending a handshake with that driver's
  Steam ID and a wrong password.
- **Departed cars stay in the event** with their car id and laps, so
  a returning driver picks them up again and a new driver never
  inherits them.  The live leaderboard drops it when the driver leaves.
  A departed car is listed in a session's results when it completed a
  lap in that session, its first out-lap included, and in the results
  file also when it only got a penalty.  The server
  keeps 64 car slots whatever `maxConnections` is, so departed cars do
  not take room from live ones.  A new car takes an empty slot first;
  when all 64 hold a car, connected or not, it takes the slot of a
  departed car under a car id never used before in the event,
  preferring one with no result row in the current session, then the
  one whose driver left first.  Only when every departed car has a row
  does one drop out of the results, with a warning in the log.
- **Pit box per car** — each joining car gets the pit box held by the
  fewest other connected cars (lowest first), kept for the whole
  connection, so drivers spawn in their own garage whatever the join
  or reconnect order.
- **Unique race numbers** enforced on join: a connection requesting
  a number already in use is bumped to `requested+1..+9`, then to
  the smallest free 1..999, then to 999, mirroring the exe's
  allocator in `FUN_140025690`.  Reconnects keep their original
  number.  The car's spawn definition carries the assigned number,
  so the track map and the timing tower agree.
- **Mid-race join controls** — `unsafeRejoin: 0` refuses fresh
  handshakes during an active race; `/lockprep` freezes the
  preparation phase.  Drivers returning to a car they drove always
  bypass both; a listed driver's first join does not.
- **Silent scanner reaper** — a TCP socket that accepts but never
  sends the handshake is dropped after 30 s.  Without the reaper a
  single port scan could pin the session-start gate and trip the
  public lobby's delist filter.
  An address may also hold only two such sockets at a time; a third
  is closed at once, so idle connects from one host cannot fill
  `maxConnections`.

### Session management

- **P / Q / R schedule** with automatic phase transitions, countdown
  timers, overtime hold, and weekend reset after the final race.  The
  end-detection phase holds a session open while a non-finished car is
  still moving on track (or, in P/Q, still on track), matching the
  stock server, so a slow finisher is not cut off; a 5-minute cap stops
  a stalled car from holding the lobby.  In a race a lapped car takes
  the flag only after the leader has finished (a car that is
  disqualified or has left does not lead, however many laps it did),
  and the lap that finishes a car is marked session over in the
  standings, so the client shows the checkered flag next to it.
  Overtime ends at the latest `sessionOverTimeSeconds` after 0:00, or
  after the leader's finish in a race, and `postRaceSeconds` /
  `postQualySeconds` always run in full afterwards, however overtime
  ended.  They also run after `/next`, and a second `/next` skips them.
- **Position-based race start** — the green flag fires when the
  leader's normalised track position crosses a randomised trigger
  inside the configured green range, with no time fallback.
  Mirrors the exe's two formation variants: `formationLapType: 3`
  (default, matching the exe's constructor) runs the silent path
  (`FUN_14012f300`) with a 1000 ms phase-4 window and no chat.
  `formationLapType: 0`, `1` or `4` runs the verbose path
  (`FUN_14012f4a0`) with a uniform 3000-5500 ms phase-4 window and
  a "Race start initialized" system chat (the exe force-downgrades 1
  to 3 on public servers).  The leader is the first car of the grid,
  whatever the order on the track, that passes the exe's per-car
  eligibility check (`FUN_1400428d0` + `FUN_1400431e0`): it must have
  reported location `Track` via `0x32`, so a car still parked in the
  paddock cannot fire the green flag.  With `formationLapType: 0` and
  `shortFormationLap: 0` it must also have driven through 0.6-0.7 of
  the formation lap or reported a sector, and the first sector that a
  car reports before it got there is dropped.
- **Race grid from qualy** — race grid derived from the most recent
  prior qualifying session's finishing order, like the exe: connected
  cars are numbered in that order without gaps, then the connected
  cars with no qualifying result.  A departed car is numbered after
  them while the grid (`maxConnections` positions) has room, so a car
  that left after qualifying never pushes a live one off the grid;
  one left without a position gets one when it comes back.
  `defaultGridPosition` in `entrylist.json` is used only when no prior
  qualifying exists.  The grid
  is broadcast (`0x3f`) the moment it is built, at the qualifying to
  race boundary, because the client lays the grid out during the
  pre-race countdown and a car missing from that list starts from
  position 10000 and is sent to the wrong formation column.  On the
  formation-to-green transition the server prints a `Race grid:`
  block followed by one `  Car N Pos M` line per slot in pole-first
  order, so the final starting order is visible in the server output
  without needing the client HUD.
- **Ranked leaderboard / results** — real-time standings on lap
  completion and, in a race, on every sector split (cars on the same
  lap rank by the last sector reached, then by when they crossed it,
  as the stock server does, in the final results too), `0x36`
  broadcast in ranked order, `0x3f` grid at the
  qualifying to race boundary, `0x3e` session results at session end.
  As on the stock server, a lap counts once the car has reported its
  sector 1, so the first lap of a car that starts from the pits counts
  even though the game flags it as an out-lap.  A full formation lap
  counts as well, the game reports it as a lap without a time, but not
  with `formationLapType: 0`, which drops its first sector.
- **Results file writer** — `results/YYYYMMDD_HHMMSS_<type>.json`
  matching the stock server schema, written when a session completes
  and, as the stock server does, when the server empties mid-session.  The top-level `laps` array logs
  every completed lap of the session in completion order, valid and
  invalid (with `isValidForBest` set from the lap-states word), uncapped
  — independent of the 16-slot ring that feeds the live leaderboard and
  the garage Previous-Laps panel.  `penalties` lists the penalties of
  each car (the last 32), the one that is still open too, with the laps
  that were left to serve it.  The last lap and the best times of a car
  that has none are 2147483647.

### Telemetry & relay

- **Periodic per-car relay** — car updates set a dirty flag on
  ingest; the tick loop fans the dirty set out once per tick
  (~333 Hz, matching `CreateTimerQueueTimer(Period=3)` in the
  exe's `main`) as `0x1e` (or `0x39` count=1 under `/mp` legacy
  netcode), mirroring FUN_14001a170 / FUN_14001a6a0 in
  accServer.exe.  The timestamps of relayed car updates, laps, splits,
  cuts, contacts and stint resets are converted from the sender's game
  clock to the receiver's.  Each clock is taken from the fastest UDP
  packet of the last 5 s and half the best round trip.
- **Weather & in-game clock** — deterministic sin/cos weather with
  seeded cycles; 5-second `0x37` broadcast carrying `weekend_time_s`
  driven by `hourOfDay` × `timeMultiplier`.  A weekend reset
  (`/resetWeekend`, `/track` or the end of the weekend) re-draws the forecast and broadcasts
  the two-phase `0x40` weekend-reset pair (friday night then first
  session), optionally validated against `weatherRules.json`.
- **Track grip model** — the `0x37` track-conditions head is the
  rubbered-in track state: each session starts from a per-track base
  grip and runs the weekend grip forecast (simulated friday-to-session
  traffic, day/night cycles) up to the session time, then evolves with
  the real summed car speed as the race runs.  Reproduces the exe head
  byte-for-byte to within float-accumulation noise.
- **Driver swap** — full endurance-style swap state machine
  (`&swap`, `0x47`/`0x48`/`0x4a`/`0x58`) for multi-driver entries.
- **Live track change** — `/track <name>` swaps the track
  mid-session with `0x4b` welcome redelivery to every client.  The race
  start zones and the limit on the car slots follow the track, and a
  server in the lobby registers again with the new one.
- **Live server-side state** — the server receives and tracks
  per-car position, speed, direction, gear, fuel, damage zones,
  lateral G, sector splits, lap times, IsOutLap / HasCut flags,
  in-pit status, mandatory-pit progress, penalty queue, and the
  per-driver swap state on every authenticated connection.  This
  state drives internal logic (penalty serve countdowns,
  mandatory-pit gating) and is exposed to
  external monitoring tools via the ServerMonitor (SMPR) protocol
  below.  Each car_update also carries 8 input bytes whose semantic
  the kunos exe never reveals; we relay them opaquely.  Anything
  outside that frame (tyre temps, suspension travel, detailed
  control traces) stays client-side and never reaches the server.
- **ServerMonitor (SMPR) protobuf side-channel** — accd's
  gameplay `tcpPort` accepts a second protocol distinguished by
  the first body byte (sim handshake `0x09` routes to the regular
  handshake handler; a `ServerMonitorConnectionRequest` protobuf
  starting with the field-1 tag `0x0a` routes to the SMPR
  handler).  The seven push message types from the kunos
  `acc_server_protocol.proto v1` schema (`0x01` REGISTRATION_RESULT,
  `0x02` SERVER_CONFIGURATION, `0x03` SESSION_STATE, `0x04`
  CAR_ENTRY, `0x05` CONNECTION_ENTRY, `0x06` REALTIME_UPDATE,
  `0x07` LEADERBOARD_UPDATE) stream out to each attached client
  with per-client `realtimeCarUpdateInterval` (clamped [50,
  10000] ms).
  Note: accd's demux differs from the kunos exe's (which sets a
  per-connection flag inside the sim handshake handler via an
  unconfirmed string match — see §12B.1 of `NOTEBOOK_B.md`).
  No public hosting tool currently speaks SMPR — accweb and
  accservermanager both parse the server's stdout log instead,
  emperorservers is closed-source — so accd ships its own
  drop-in client at `tools/smpr-inspect/` (stdlib-only Python,
  text / JSON / raw output modes) and a Go-compatible
  log-scraping bridge at `tools/accweb-bridge/`.

### Admin & moderation

- **Chat / console commands**: `/admin`, `/next`, `/restart`,
  `/resetWeekend`, `/kick`, `/ban`, `/dq`, `/tp5`, `/tp15`, `/dt`,
  `/sg10..30` (stop-and-go, always collision), `/clear`, `/cleartp`,
  `/clear_all`, `/ballast`, `/restrictor`, `/track`, `/tracks`,
  `/connections`, `/hellban`, `/lockprep`, `/unlockprep`,
  `/latencymode`, `/manual entrylist`, `/manual start`, `/wt`,
  `/go` / `/start`, `/report`,
  `/broadcast` (aliases `/say`, `/announce`),
  `/debug <conditions|bandwidth|qos>`.  Driver `&` commands: `&swap`,
  `&delta <default|error|diff>`, `&formation`, `&connections`.
- **Penalty system** — one open penalty per car, which a second one
  replaces with a harder one as on the stock server, and a separate
  total of time penalties.  Mandatory pitstop tracking, 3-lap deadline
  countdown for DT/SG with auto-DQ on miss.
  Pit-speeding is detected and reported by the AC2 client (the server
  relays it), matching the dedicated server.  The mandatory pit and
  driver stint checks run as each car takes the flag, so a driver who
  leaves before the race ends still gets the penalty.  A DT or SG that
  is still open there becomes a time penalty of 30 to 60 s, twice that
  at Indianapolis and 80 to 160 s at Spa.  Time penalties are added to
  the race time in the final standings and in the results file.
- **Persistent bans** — `/ban` writes to `cfg/banlist.txt` and
  survives restarts; banned Steam IDs are rejected on reconnect.

### Integration

- **LAN discovery** — UDP 8999 broadcast response so clients on the
  same network find the server automatically.  Replies are limited to
  one per second per source IP and 16 per second overall, so the
  responder cannot be used as a reflection amplifier.
- **Public lobby registration** — `registerToLobby: 1` connects to
  the Kunos lobby backend so the server is listed in the in-game
  server browser.  Set `0` for direct-IP-only private servers.
- **Entry list** — `entrylist.json` populates slots; with
  `forceEntryList: 1`, only listed Steam IDs are accepted.  With
  `forceEntryList: 0`, listed drivers can join past `maxCarSlots`.
- **BoP** — `bop.json` lines for the event track and the car model are
  added to the entry list ballast/restrictor each time a car joins;
  `/ballast` and `/restrictor` send `0x53` to the affected car.  The
  leaderboard shows both values of each car.
- **Debug tracing** — `-d` flag or `debug` console command enables
  full wire hexdump of every message.
- **OpenBSD support** — builds on OpenBSD 7.9 arm64 (celeborn deploy
  target), runs under `pledge("stdio rpath wpath cpath inet")` +
  `unveil(cfg, results)` after binding ports.
- **Linux sandbox** — on Linux accd applies the equivalent
  `seccomp-BPF` syscall allowlist (matching the pledge surface,
  with `SCMP_ACT_KILL_PROCESS` default) and a `Landlock` ruleset
  scoped to `cfg/` and `results/` (matching unveil).  Both fall
  through gracefully when the kernel or `libseccomp` is missing.
- **Zero idle CPU** — with no driver in a car the main loop
  blocks in `poll()` for up to 100 ms per iteration, so the
  daemon sits near 0 % CPU until the first driver joins and
  the 333 Hz tick resumes.  Carless spectators and monitor
  connections do not start it.
- **Low CPU with drivers on Linux** — the loop sleeps between two
  ticks.  Other systems keep a core busy while a driver is on.

### Known limitations

- Single-threaded event loop.  The stock Kunos exe is multi-threaded
  (CONCRT worker queue + per-client threads) running at 333 Hz.
  accd matches the 333 Hz cadence with one non-blocking `poll()`
  loop and a 256-packet UDP drain burst, intentionally different
  from the exe's concurrency model but emitting on the same
  wall-clock schedule.  With no driver in a car the loop
  blocks in `poll()` for up to 100 ms so the daemon idles near
  0 % CPU; the 333 Hz tick resumes the instant the first driver
  joins.  It is a busy-wait except on Linux, where the loop sleeps in
  `ppoll()` until the next tick.
- `isCPServer` + `competitionRatingMin/Max` gate joins: a CP server
  accepts connections only during Free Practice and rejects a player
  whose wire-declared competition rating falls outside the window.  The
  rest of the CP-server stack (`isCPInvServer`, `region`, etc.) is still
  parsed and stored but never acted on — those require the Kunos ranked
  backend we can't reach from a third-party deployment.  Same goes for
  `useGt2Tracks` / `useN24` and `centralEntryListPath`.
- The lobby's `0xf3` CP-event push (the backend telling a CP-enrolled
  server to switch to its next scheduled event) is parsed and applied
  defensively — new track + session list, all players disconnected, then a
  weekend reset, mirroring the stock server.  Because accd is never
  CP-enrolled it will not receive this from the real lobby, so its wire
  layout is reverse-engineered with no capture to validate against: every
  field is bounds-checked and any desync aborts before touching state, and
  the entry roster is logged but not swapped (the per-entry layout is not
  resolvable with confidence).
- When the last connection leaves a running session accd resets the
  session to WAITING, matching the stock server.
  `randomizeTrackWhenEmpty` also picks a new random track on each such
  reset.  `useIgtDlcTracks` and `useBgtDlcTracks` add the respective
  GT3 DLC tracks to that random pool (oval and the GT4 layout are never
  picked).

---

## Building

Portable C99, builds with either BSD or GNU `make`, no dependencies
beyond libc + iconv + libm.  Optional dependencies on Linux:
`libbsd-dev` for `arc4random_uniform`, `libseccomp-dev` for the
syscall sandbox.  Each is detected by a link-time probe and the build
proceeds without it if missing.

### Linux

```sh
sudo apt-get install build-essential libbsd-dev libseccomp-dev
cd accd
make
```

Tested on Debian sid aarch64 with `gcc 15.2.0`.  Built with the
standard hardening triad: `-D_FORTIFY_SOURCE=2 -fstack-protector-strong
-Wformat-security -fPIE` on the compile side and `-pie -Wl,-z,relro
-Wl,-z,now -Wl,-z,noexecstack` on the link side, so the resulting
ELF has PIE + full RELRO + BIND_NOW + non-executable stack.

At runtime `accd` drops privileges via `seccomp-BPF` (allowlist of
~70 syscalls mirroring OpenBSD's `pledge("stdio rpath wpath cpath
inet")`) and a `Landlock` ruleset scoped to `cfg/` and `results/`
(mirroring `unveil`).  Both features degrade gracefully if missing
at build or runtime; pre-5.13 kernels skip Landlock with a
`log_warn`, sanitizer builds and 32-bit builds skip seccomp.

### OpenBSD

```sh
cd accd
make
```

The Makefile auto-detects `/usr/local/include/iconv.h` and links
`-liconv` when iconv is not in libc.  Tested on OpenBSD 7.9 arm64
with `clang 19.1.7`.  After changing a `#include` in any `.c` or
`.h`, run `make depend` to refresh the inline header-dependency
block at the bottom of the Makefile (regression-tested by
`tests/integration/run_makefile_deps_fresh.sh`).

### Install

```sh
cd accd
make install                                     # /usr/local/bin + man1
make install PREFIX=/usr DESTDIR=/tmp/staging    # for packaging
```

See `accd(1)` for the full reference.

---

## Running

### Configuration files

`accd` expects a `cfg/` directory containing JSON files.  Each file
may be UTF-16 LE (the format `accServer.exe` writes), with or without
a BOM, or plain UTF-8 — detection is automatic.

```sh
./accd                           # uses ./cfg/
./accd /path/to/other/cfg        # explicit path
./accd -c /path/to/cfg           # alternative syntax
./accd -d                        # enable debug tracing
./accd -V                        # print version and exit
```

<details>
<summary><b>configuration.json — network</b></summary>

```json
{
    "udpPort": 9231,
    "tcpPort": 9232,
    "maxConnections": 30,
    "registerToLobby": 0,
    "statsUdpPort": 0,
    "configVersion": 1
}
```

`statsUdpPort` is optional: when non-zero the server pushes a 1 Hz
`0xbe` state snapshot to `127.0.0.1:<port>` for local monitoring
tools (never routed off loopback).  `0` disables it.

`maxConnections` is also the **upper bound on the advertised slot
count** — see [How many car slots can the server advertise?](#how-many-car-slots-can-the-server-advertise).
If you've configured `maxCarSlots: 30` but `maxConnections: 24`,
the server browser will show 24, not 30.  A `maxConnections` below 1
falls back to the default 30, and one above 64 is clamped to 64.

SMPR monitors take their TCP connection from the same `maxConnections`
pool as drivers, while drivers alone are capped by `maxCarSlots`.  To
keep every car slot free while monitors are attached, set
`maxConnections` to `maxCarSlots` plus the number of monitors, e.g.
`maxCarSlots: 10` and `maxConnections: 11` for one dashboard.  The
advertised slot count stays at `maxCarSlots`.

</details>

<details>
<summary><b>settings.json — identity and policy</b></summary>

```json
{
    "serverName": "My accd server",
    "password": "",
    "adminPassword": "my-admin-pass",
    "spectatorPassword": "",
    "maxCarSlots": 30,
    "allowAutoDQ": 1,
    "lanDiscovery": 1,
    "useAsyncLeaderboard": 0,
    "unsafeRejoin": 0,
    "ignorePrematureDisconnects": 0,
    "dumpLeaderboards": 0,
    "configVersion": 1
}
```

| Key | Default | Meaning |
|---|---|---|
| `password` | `""` | Required to join as a driver; empty means open.  As on the stock server, a listed server with a password counts as private: it keeps its own event rules, forced entry list, formation type and slot count, and the lobby is told that there is a password. |
| `adminPassword` | `""` | Used in-game via `/admin <pw>` to elevate to admin. The log shows `/admin [redacted]` instead of the attempt. |
| `spectatorPassword` | `""` | Admits the client as a carless spectator: no car slot, excluded from the grid/leaderboard and driver count, but receives all broadcasts to watch. |
| `allowAutoDQ` | `1` | `0` caps repeated-cutting escalation at a 30 s stop&go instead of disqualifying.  A failed DT/SG serve still disqualifies, matching the dedicated server (allowAutoDQ gates only the cutting force). |
| `registerToLobby` | `0` | `1` lists the server publicly in the ACC browser.  A listed server without a `password` is a *public server* unless it is a CP server; every other server is private. |
| `lanDiscovery` | `1` | `0` closes the UDP 8999 discovery responder, so the server is invisible to the client's LAN and direct-IP find; it stays reachable via lobby registration or a known address and port. |
| `useAsyncLeaderboard` | `0` | Leaderboard fan-out is event-driven (every standings change) in both modes; `1` also runs a 75 s heartbeat on top as a defense-in-depth refresh. |
| `unsafeRejoin` | `0` | Default refuses fresh mid-race handshakes (race locked), matching the exe; `1` allows them.  Inverse of `isRaceLocked`, which overrides it when present. |
| `formationLapType` | `3` | Race-start variant (matches exe ctor default). `3` / `5` = silent path (`FUN_14012f300`, 1000 ms phase-4 window, no chat — public-server default). `0` / `1` / `4` = verbose path (`FUN_14012f4a0`, random 3000-5500 ms window, "Race start initialized" chat; the exe force-downgrades `1` to `3` on public servers). `2` is rejected and snapped to `3` by both the exe and accd. |
| `isPrepPhaseLocked` | `0` | `1` freezes the preparation phase; returning drivers still pass (same knob as the `/lockprep` admin command). |
| `shortFormationLap` | `1` | `1` = short formation lap, `0` = full formation lap.  As on the stock server, a public server always uses `1`. |
| `writeLatencyFileDumps` | `0` | `1` writes `results/latency_<timestamp>_<P|Q|R>.csv` — per-keepalive row per authenticated conn with `mono_ms,conn_id,steam_id,avg_rtt_ms,clock_offset_ms`.  Rotates at each session boundary. |
| `latencyStrategy` | `0` | Which ping the server sends to the clients and uses to refresh the session state: `0` = average round trip (Mode B, the dedicated-server default), non-zero = lowest round trip with clock drift (Mode A).  Relayed timestamps do not depend on it.  Runtime-togglable via `/latencymode`. |
| `doDriverSwapBroadcast` | `1` | `0` suppresses the 0x47 driver-swap-state fan-out; swap progress stays on the swapping car. |
| `ignorePrematureDisconnects` | `0` | `0` force-drops an authenticated client that goes UDP-silent for over 5s; `1` tolerates the silence (no force-drop). |
| `dumpLeaderboards` | `0` | `1` writes the session results to `results/` when a session completes, and for the abandoned session when the last client leaves.  A race that never reached its green flag is skipped, as on the stock server. |
| `dumpEntryList` | `0` | `1` writes the cars on the server to `results/YYMMDD_HHMMSS_entrylist.json` when a session completes, with each car's finishing position as its `defaultGridPosition`.  A second dump in the same second gets a `_2`, `_3`, ... suffix.  `cfg/entrylist.json` is never overwritten.  Disabled on public servers other than CP servers. |
| `maxCarSlots` | `30` | Advertised car capacity (exe ctor default).  A public server's rating-gate clamp reduces this to 10 unless you raise the rating requirements; a private server (not listed, or with a join `password`) keeps the full value.  See [How many car slots can the server advertise?](#how-many-car-slots-can-the-server-advertise) for the full chain of clamps: `maxConnections`, the public-MP 30-cap, the rating-gate formula, and the per-track pit count. |
| `trackMedalsRequirement` | `-1` | Minimum track-medals (0..5) to join, or `-1` to leave the server open to unrated players.  On public servers, each medal also adds 1 to the advertised slot cap, up to a maximum of +3.  No effect on private servers.  Set `0` only if you specifically want a ranked-only server (the ACC browser then refuses unrated joiners). |
| `safetyRatingRequirement` | `-1` | Minimum SA rating (0..99) to join, or `-1` to leave open.  On public servers, adds `SA × 0.25` to the advertised slot cap (SA 70 → +17.5, SA 99 → +24.75, bounded by the 30-slot ceiling).  No effect on private servers. |
| `racecraftRatingRequirement` | `-1` | Minimum RC rating (0..99) to join, or `-1` to leave open.  Does NOT affect the advertised slot cap. |
| `isCPServer` | `0` | `1` restricts joins to Free Practice and gates on the competition-rating window below. |
| `competitionRatingMin` / `competitionRatingMax` | `0` / unbounded | On a CP server, the client-declared competition rating must fall within `[min, max]` to join. |
| `maxMonitors` | `max_connections / 4` (min 2) | Cap on simultaneous SMPR observer connections so monitors can't starve sim drivers out of the shared slot pool.  `0` disables observers entirely. |
| `maxMonitorsPerIp` | `2` | Per-source-IP observer cap.  Stops a single host from filling the global observer quota. |

</details>

<details>
<summary><b>event.json — track, weather, schedule</b></summary>

```json
{
    "track": "monza",
    "preRaceWaitingTimeSeconds": 80,
    "sessionOverTimeSeconds": 120,
    "ambientTemp": 22,
    "cloudLevel": 0.1,
    "rain": 0.0,
    "weatherRandomness": 1,
    "formationTriggerNormalizedRangeStart": 0.80,
    "greenFlagTriggerNormalizedRangeStart": 0.89,
    "greenFlagTriggerNormalizedRangeEnd":   0.96,
    "sessions": [
        { "hourOfDay": 12, "dayOfWeekend": 2, "timeMultiplier": 1,
          "sessionType": "P", "sessionDurationMinutes": 10 },
        { "hourOfDay": 14, "dayOfWeekend": 2, "timeMultiplier": 1,
          "sessionType": "Q", "sessionDurationMinutes": 10 },
        { "hourOfDay": 16, "dayOfWeekend": 3, "timeMultiplier": 2,
          "sessionType": "R", "sessionDurationMinutes": 20 }
    ],
    "configVersion": 1
}
```

Session types: `P` (Practice), `Q` (Qualifying), `R` (Race).
At least one `P` or `Q` session is required; like the stock server,
`accd` refuses to start with an empty or race-only list.

`preRaceWaitingTimeSeconds` sets the pre-session countdown before the
**race** only; practice and qualifying use a fixed 3 s pre-session
window, matching the stock server.

The three `formationTrigger*` / `greenFlag*` keys override the built-in
defaults for the position-based race-start gate (normalized track
positions 0..1).  Shown above at the exe's compiled-in fallback
values; leave absent to use them.  They apply to the track in this file:
`/track` always takes the built-in positions of the track it sets, as
the stock server does.

</details>

<details>
<summary><b>entrylist.json — optional pre-populated slots</b></summary>

Pre-assigns car entries with driver info, ballast, restrictor, and
grid positions.  If absent, the server accepts any client into the
first available slot.  With `forceEntryList: 1`, only Steam IDs in
the entry list are accepted.

With `forceEntryList: 0`, a listed driver can still join when
`maxCarSlots` is reached, as long as the track has a free pit box.  An
entry without a `raceNumber` leaves the driver the number they chose.
The cup comes from the driver's own category, or from `driverCategory`
when the entry has `overrideDriverInfo: 1`; the names stay those of the
game.

The list holds up to 256 drivers with `forceEntryList: 0`, and up to 64
entries with `forceEntryList: 1`.

</details>

<details>
<summary><b>assistRules.json — optional limits on driver aids</b></summary>

```json
{
    "stabilityControlLevelMax": 100,
    "disableAutosteer": 0,
    "disableAutoPitLimiter": 0,
    "disableAutoGear": 0,
    "disableIdealLine": 0
}
```

`stabilityControlLevelMax` is the most stability control a driver can
use, in percent.  A `disable...` key set to `1` takes that aid away from
every driver.  As on the stock server, a public server ignores this
file, and `disableAutoClutch`, `disableAutoEngineStart`,
`disableAutoWiper` and `disableAutoLights` are accepted but do nothing.

</details>

<details>
<summary><b>bop.json — optional per track and car model BoP</b></summary>

```json
{
    "entries": [
        { "track": "monza", "carModel": 35, "ballastKg": 10, "restrictor": 2 },
        { "track": "silverstone", "carModel": 2, "ballastKg": -5 }
    ]
}
```

Each time a car joins, reconnects included, every line whose `track`
and `carModel` match the event track and the car is added to the car's
`entrylist.json` ballast and restrictor.  `ballastKg` is in kg, may be
negative, and is clamped to `-40..40`; `restrictor` is in percent,
clamped to `0..20`.  The sum is clamped to the same ranges.  `track`
must be the plain track name (`monza`, not `monza_2019`); a line with
an unknown track is logged with `Track ... doesn't exist, BoP line is
ignored` and skipped.  `/ballast` and `/restrictor` override the result
until the car rejoins, and `/manual entrylist` saves the entry list
values without the BoP added, to `results/YYMMDD_HHMMSS_entrylist.json`.

</details>

<details>
<summary><b>weatherRules.json — optional weekend-weather constraints</b></summary>

```json
{
    "isActive": true,
    "withLogging": false,
    "abortSimulationsAfterMs": 300,
    "raceTempMin": -1,
    "raceTempMax": -1,
    "maxTempDifference": -1,
    "raceRainMin": -1.0,
    "raceRainMax": -1.0,
    "minRainDifference": -1.0,
    "maxRainDifference": -1.0,
    "minCloudLevel": -1.0,
    "maxCloudLevel": -1.0,
    "raceRainChanges": -1
}
```

Optional file.  When `isActive` is set, a weekend reset re-draws the
forecast until it satisfies every bound (or `abortSimulationsAfterMs`
elapses), matching the stock server.  Each bound is ignored when left
at `-1` / `-1.0`.  Temperatures are °C, rain and cloud are `0..1`.
`maxTempDifference` / `minRainDifference` / `maxRainDifference` bound
the spread across the session window; `raceRainChanges` (`>= 1`)
requires the forecast to contain both a dry and a wet period.
`withLogging` logs each rejected draw.  With no file present, weather
validation is skipped.

</details>

<details>
<summary><b>Fetching stock Kunos config files via steamcmd</b></summary>

```sh
steamcmd +@sSteamCmdForcePlatformType windows \
         +force_install_dir /path/to/acc-server \
         +login <your steam username> \
         +app_update 1430110 validate +quit
cp -r /path/to/acc-server/server/cfg ./cfg
```

Stock files are UTF-16 LE; `accd` reads them as-is.  To convert to
UTF-8 for hand-editing:

```sh
iconv -f UTF-16LE -t UTF-8 cfg/settings.json | tr -d '\r' > tmp \
  && mv tmp cfg/settings.json
```

</details>

### How many car slots can the server advertise?

The slot count an operator wants to advertise (`maxCarSlots`) is
the result of a chain of clamps.  Both the kunos exe
(`FUN_1400214b0`) and accd apply them in this order:

1. **`maxConnections` cap (`configuration.json`)** — if
   `maxConnections < maxCarSlots`, the advertised count is
   reduced to `maxConnections`.  Operators on hardware-
   constrained hosts (Pi 4, low-RAM VPS) often set
   `maxConnections` lower than they realise and bump into this
   first.  *Always applied, public or private.*
2. **Global 30-cap (public MP only)** — the kunos lobby refuses
   to publish more than 30 slots for any public server.  Private
   servers (not listed, or with a join `password`) are not affected.
3. **Rating-gate formula (public MP only)** — for public servers
   the lobby additionally clamps using
   `min(30, 10 + min(3, trackMedalsRequirement) + safetyRatingRequirement × 0.25)`.
   To reach 30 you need `trackMedalsRequirement: 3` AND
   `safetyRatingRequirement ≥ 68` (kunos's diagnostic says "3 TM
   + 70 SA").  Without rating gates the public cap is 10.
   Private servers skip this clamp entirely.
4. **Pit count (per-track)** — every ACC circuit has a hard pit-
   box count; the lobby clamps the advertised count to it.  Most
   tracks have ≥ 30 pits; the few that don't (short layouts) cap
   below their nominal slot count.  It follows the track when that
   changes on a running server.

So the practical decision tree:

| What you want | How to configure |
|---|---|
| Advertise N ≤ 10 slots on any server | leave rating gates at 0, set `maxConnections ≥ N` and `maxCarSlots: N` |
| Advertise 11–30 on a **private** server (`registerToLobby: 0` or a join `password`) | set `maxConnections ≥ N` and `maxCarSlots: N`; rating gates don't matter |
| Advertise 11–13 on a **public** server (`registerToLobby: 1`, no `password`) | add `trackMedalsRequirement: 3` (each medal = +1, max +3) |
| Advertise up to 30 on a **public** server | add `trackMedalsRequirement: 3` + `safetyRatingRequirement: 70` |

`racecraftRatingRequirement` does **not** affect the slot count —
it only gates which drivers can join.  accd mirrors all four
clamps locally (#2 and #3 only on a public server) so
the server-side count matches the lobby's advertised number.

### Starting the server

```sh
cd accd
./accd
```

```
2026-04-18 08:19:24 INFO accd phase 1 starting (pid 78045)
2026-04-18 08:19:24 INFO config: tcp=9232 udp=9231 max=30 lan=1 track="monza"
2026-04-18 08:19:24 INFO lan discovery listening on udp/8999
2026-04-18 08:19:24 INFO admin console enabled (type 'help' for commands)
2026-04-18 08:19:24 INFO listening: tcp/9232 udp/9231 (Ctrl-C to stop)
```

Stop with `Ctrl-C`, `quit` at the console, or `kill -TERM <pid>`.
Connected drivers get a "Server is shutting down" notice first; accd
waits at most 500 ms for it to reach them before closing their
connections.  The stock server sends nothing on shutdown.

### Firewall / ports

| Port | Proto | Purpose |
|-----:|:-----:|---------|
| 9232 | TCP | Game connection (handshake, chat, session data) **and** SMPR (ServerMonitor protobuf) — same listener, demultiplexed at the first frame |
| 9231 | UDP | Car telemetry (position, inputs, timing) |
| 8999 | UDP | Client discovery (required for in-game find) |

Ports 9232 and 9231 are configurable in `configuration.json`; UDP
8999 is fixed by the ACC protocol.  All three must be open.

Purpose-built SMPR monitoring clients (see "ServerMonitor (SMPR)
protobuf side-channel" above) connect to the game TCP port and
send a `ServerMonitorConnectionRequest` protobuf as their first
frame — accd distinguishes them from sim clients automatically.
The bundled `tools/smpr-inspect/smpr-inspect.py` is the reference
implementation; point it at any accd-hosted server to stream live
state in text or NDJSON form.  Firewall the TCP port appropriately
if you do not want public monitoring.

### Connecting from the ACC client

On the client machine:

```
%userprofile%\Documents\Assetto Corsa Competizione\Config\serverList.json
```

(macOS / CrossOver: `~/Documents/Games/Assetto Corsa Competizione/Config/serverList.json`)

```json
{ "leagueServerIP": "192.168.1.100" }
```

The server appears in the in-game multiplayer server list.

### Admin console

When stdin is a TTY, an interactive admin console runs alongside the
server:

```
$ ./accd
help
commands (leading / optional):
  help                show this list
  status              session phase, connections, tick
  show cars           list car slots in use
  show conns          list active connections
  next                advance to next session
  restart             restart current session
  kick <num>          kick car by race number
  ban <num>           kick + persistent ban
  dq <num>            disqualify
  tp5 <num>           5s time penalty (tp5c = collision)
  tp15 <num>          15s time penalty (tp15c)
  dt <num>            drive-through (dtc)
  sg10 <num>          10s stop-and-go (sg10c..sg30c)
  clear <num>         clear penalties for car
  cleartp <num>       clear time penalties only
  clear_all           clear all penalties
  ballast <n> <kg>    assign ballast
  restrictor <n> %    assign restrictor
  track [name]        show or change track
  tracks              list available tracks
  connections         list connections (also broadcasts)
  debug               toggle debug tracing
  quit                shut down the server
```

Leading `/` is optional (both `next` and `/next` work).  Console
replies go to stdout, server logs go to stderr — split with
`./accd 2>accd.log`.

When stdin isn't a TTY (e.g. `./accd < /dev/null` or systemd) the
console disables itself and the server runs headless.  All admin
commands remain available via in-game chat after `/admin <password>`.

### Reading live state with smpr-inspect

`tools/smpr-inspect/smpr-inspect.py` is a drop-in CLI client that
speaks accd's ServerMonitor protobuf side-channel.  Stdlib-only
Python 3.10 or later — no `pip install` needed.

```sh
# Live tail (default text output, ~per-tick updates):
tools/smpr-inspect/smpr-inspect.py 127.0.0.1:9232

# NDJSON to a file, capture 60 s for offline analysis:
tools/smpr-inspect/smpr-inspect.py acc.example.com:9232 \
    -o json -t 60 > race.ndjson

# Filter for leaderboard updates only:
tools/smpr-inspect/smpr-inspect.py acc.example.com:9232 -o json \
    | jq -c 'select(.type=="Leaderboard")'

# Wire raw decoded fields into a custom dashboard / Slack bot /
# Prometheus exporter -- one event per JSON line is the API.
tools/smpr-inspect/smpr-inspect.py acc.example.com:9232 -o json \
    | python3 my_dashboard.py
```

The inspector decodes all seven SMPR message types
(`RegistrationResult`, `ServerConfiguration`, `SessionState`,
`CarEntry`, `ConnectionEntry`, `RealtimeUpdate`, `Leaderboard`)
matching the field numbers in `accd/monitor.h`.  See
`tools/smpr-inspect/README.md` for the full CLI reference,
compatibility caveats, and use-case recipes.

Operators who already run [accweb](https://github.com/assetto-corsa-web/accweb)
should look at `tools/accweb-bridge/` instead — that path wraps
accd so accweb's stdout-scraping pipeline picks up the kunos-
format log lines `log_kunos()` emits (see "Telemetry & relay"
above).

### Background service

Quick headless run:

```sh
./accd 2>accd.log &
```

Production: grab a prebuilt artifact from the
[latest release](https://github.com/renaudallard/assettocorsa_competizione_server/releases/latest)
— `.deb` (Ubuntu / Debian), `.rpm` (Fedora / Rocky), the static-musl
`accd-<ver>-linux-static-<arch>.tar.gz` that runs on any Linux distro
regardless of installed libc, or the macOS universal
`accd-<ver>-macos-universal.tar.gz` (an `accd.app` bundle that runs on
both Intel and Apple Silicon).  Every Linux artifact is shipped for
both `amd64` (`x86_64`) and `arm64` (`aarch64`); FreeBSD is amd64-only.
Install the package and use the shipped systemd unit (runs as an
unprivileged dynamic user, sandboxed):

```sh
sudo systemctl enable --now accd
# config files go in /var/lib/accd/cfg/
```

### Quick smoke test

Reject path (wrong protocol version, expect 14-byte `0x0c`):

```sh
printf '\x03\x00\x09\x99\x00' | nc -q 1 127.0.0.1 9232 | xxd
# expects: 0e 00 0c 07 00 00 00 00 99 00 00 00 00 01 00 00
```

Accept path (correct version `0x100`, empty password):

```sh
printf '\x04\x00\x09\x00\x01\x00' | nc -q 1 127.0.0.1 9232 | xxd
# expects: large response starting with 0b 0f 24 ...
```

### Full test suite

```sh
cd accd
make test                # handshake + reject smokes + welcome-trailer walk
```

For the full integration suite (60+ scripts covering every wire
message — handshake, welcome trailer, lobby protocol, penalty
ladder, driver swap, weather cadence, leaderboard byte-decode,
multi-driver team entries, …) `cd tests/integration && ./run_*.sh`.
Tests that need >60 s (soak, phase-collapse, race-cycle) gate on
`SKIP=1` for CI smoke runs.  accd's wire output is byte-exact
against accServer.exe in the characterised scenarios, with one known
difference: the status word of the laps of a disqualified car.

Four GitHub Actions workflows run on every push:

- **Sanitizers (ASAN/UBSAN/TSAN)** — builds `accd` with clang
  `-fsanitize=address,undefined`, runs the welcome-trailer walker
  through the instrumented binary to catch UAF / leak / OOB /
  signed-overflow.  Sandbox self-disables under the sanitizer build.
- **Fuzz** — 60-s libFuzzer harness of `json_parse` seeded from the
  project's own `cfg/*.json`.
- **Autorelease** — on `VERSION` bumps, creates a GitHub release
  and chains the Release Packages workflow.
- **Release Packages** — fans out across Debian / Ubuntu / Fedora /
  Rocky / Alpine / static-musl / macOS-universal / FreeBSD targets,
  builds amd64 + arm64 (Linux), and uploads the binaries / .deb /
  .rpm / .tar.gz artifacts to the release.

---

## Scope & legal posture

- **In scope**: private-multiplayer gameplay against the stock ACC
  client, running on Linux, OpenBSD, or FreeBSD, without Wine.
- **Out of scope**: the Community Competition rating / competition-
  point system, and anything that requires running Kunos code.

<details>
<summary><b>Legal posture (EU Directive 2009/24/EC, Article 6)</b></summary>

This is an independent-program reimplementation pursued for
**interoperability** purposes only, relying on the carve-out in
Article 6 of EU Directive 2009/24/EC on the legal protection of
computer programs, which permits reverse engineering of a computer
program when necessary to obtain the information needed to achieve
interoperability of an independently created program.

- You must own a legitimate copy of Assetto Corsa Competizione on
  Steam to make any use of this project.
- This repository ships **no Kunos code and no Kunos assets** — only
  an independent clean-room specification and an independent
  implementation.
- The specification in `notebook-b/` is derived exclusively from
  public documentation shipped by Kunos with the ACC Dedicated
  Server Steam tool (app 1430110) and from observations rewritten
  in the author's own words.
- A separate working set of dirty notes exists locally for
  reverse-engineering use during development.  These are gitignored
  and **never published**; only the clean-room specification is
  public.

</details>

---

## Repository layout

<details>
<summary>Tree</summary>

```
.
├── README.md                This file.
├── LICENSE                  BSD-2-Clause license.
├── VERSION                  Version number (triggers releases).
├── notebook-b/
│   └── NOTEBOOK_B.md        The public clean-room protocol spec.
├── accd/                    The C implementation (30 modules).
│   ├── main.c               Poll loop + signal handling + lifecycle.
│   ├── bans.{c,h}           Persistent kick / ban list.
│   ├── bcast.{c,h}          Broadcast helpers (TCP + UDP relay).
│   ├── chat.{c,h}           Admin chat commands + penalty dispatch.
│   ├── config.{c,h}         JSON config reader (UTF-16 LE or UTF-8).
│   ├── console.{c,h}        stdin admin console (poll-driven).
│   ├── dispatch.{c,h}       TCP / UDP message dispatchers.
│   ├── entrylist.{c,h}      entrylist.json and bop.json reader.
│   ├── handlers.{c,h}       Per-msg-id handlers (22 TCP + 7 UDP).
│   ├── handshake.{c,h}      ACP_REQUEST_CONNECTION + 0x0b + welcome.
│   ├── io.{c,h}             Byte buffer + TCP framing layer.
│   ├── json.{c,h}           Recursive-descent JSON parser.
│   ├── lan.{c,h}            UDP 8999 LAN discovery handler.
│   ├── lobby.{c,h}          Kunos public-lobby client.
│   ├── log.{c,h}            Timestamped logger + hexdump.
│   ├── monitor.{c,h}        ServerMonitor protobuf message builders.
│   ├── msg.h                All message id constants + enums.
│   ├── net.{c,h}            tcp_listen / udp_bind helpers.
│   ├── pb.{c,h}             Minimal protobuf encoder + decoder.
│   ├── penalty.{c,h}        Per-car penalty queue.
│   ├── prim.{c,h}           Primitive readers / writers + strings.
│   ├── probe.c              Standalone protocol probe tool.
│   ├── ratings.{c,h}        Persistent SA/TR rating ledger.
│   ├── relay_clock.c        Relayed timestamps on the receiver's clock.
│   ├── results.{c,h}        Session results JSON writer.
│   ├── sandbox.{c,h}        pledge/unveil (OpenBSD), seccomp/Landlock (Linux).
│   ├── session.{c,h}        Session phase machine + standings sort.
│   ├── smpr.{c,h}           ServerMonitor protobuf protocol handler.
│   ├── state.{c,h}          Per-conn / global server state structs.
│   ├── tick.{c,h}           Event-driven relay + periodic broadcasts.
│   ├── weather.{c,h}        Deterministic sin/cos weather simulator.
│   └── Makefile
│   ├── tests/
│   │   ├── smoke_handshake.py      python wire-level smoke
│   │   ├── smoke_reject_codes.py   reject-code matrix
│   │   ├── fake_client.py          11-anchor welcome-trailer walker
│   │   └── integration/            111 shell-driven integration tests
│   └── fuzz/
│       └── fuzz_json.c             libFuzzer harness for json_parse
├── tools/
│   ├── accweb-bridge/       accServer.exe-shaped wrapper that lets
│   │                        the upstream `accweb` web manager drive
│   │                        accd unchanged (see README inside).
│   ├── bot/                 Local sim-client simulator used by the
│   │                        integration tests.  `bot.c` drives the
│   │                        wire path with realistic input_a/b
│   │                        bytes derived from per-tick physics;
│   │                        defaults to a synthetic stadium loop
│   │                        when no `--track` CSV is supplied.
│   └── smpr-inspect/        Drop-in Python CLI client for accd's
│                            SMPR protobuf side-channel.  Text or
│                            NDJSON output; stdlib-only.
├── debian/                  Debian/Ubuntu packaging.
├── redhat/                  Fedora/Rocky RPM spec.
└── .github/workflows/       CI: autorelease, release-packages
                             (Ubuntu / Debian / Fedora / Rocky /
                             Alpine / static-musl / macOS /
                             FreeBSD; amd64 + arm64 on Linux),
                             sanitizers (ASAN + UBSAN + TSAN),
                             fuzz (libFuzzer for json).
```

</details>

29 modules, ~24,100 lines of portable C99.  No dependencies beyond
libc, iconv, and libm; on Linux `libbsd-dev` (for `arc4random_uniform`)
and `libseccomp-dev` (for the syscall sandbox) are recommended.
Releases ship `.deb` (Ubuntu / Debian), `.rpm` (Fedora / Rocky), an
Alpine `.tar.gz`, a static-musl Linux `.tar.gz` that runs on any
distro, a macOS universal `.tar.gz` (Intel + Apple Silicon `accd.app`),
and a FreeBSD `.tar.gz` — amd64 and arm64 for every Linux target,
universal for macOS, amd64 only for FreeBSD.  All artifacts carry a
published `SHA256SUMS` for integrity verification.

---

## Contributing

This project follows strict clean-room discipline.  Before
contributing, read **§ 0** of
[`notebook-b/NOTEBOOK_B.md`](notebook-b/NOTEBOOK_B.md).  In short:

- Every fact in the public spec must trace to a public source:
  handbook, SDK, changelog, default configs, shipped sample logs.
- Static or dynamic analysis of `accServer.exe` is kept in your own
  private dirty-notes directory (`notebook-a/` by convention,
  gitignored) and **never committed**.
- Facts promoted to the public spec must be rewritten, in your own
  words, as protocol-level statements about what bytes go on the
  wire — not as statements about any particular implementation.

---

## Acknowledgments

Thanks to the community members who report problems, send captures, and
help track them down.  Special thanks to
[@bandrefilipe](https://github.com/bandrefilipe) for bug reports, packet
captures, and testing that helped find and fix several issues.

---

## License

[BSD-2-Clause](LICENSE).  The clean-room specification in
`notebook-b/` is published under the same terms.

Nothing in this repository is authored, endorsed, or licensed by
Kunos Simulazioni or 505 Games.

---

## Support this project

If you find accd useful, you can support development:

[![PayPal](https://img.shields.io/badge/PayPal-Donate-blue.svg?logo=paypal)](https://www.paypal.me/RenaudAllard)
