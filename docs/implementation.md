# FleetGuard — project flow and implementation

FleetGuard is a vehicle-side telemetry and safety stack for commercial trucks, built on
QNX 8.0. It replays (or, with new sensor code, reads) four sensor streams, judges them in a
100 Hz hard-real-time loop, raises latched alarms for overload, tire blowout, fuel theft and
GPS loss, and publishes a once-a-second snapshot over MQTT to a browser dashboard. The
network is an output, not a dependency: a dead broker or a killed publisher cannot stall the
safety loop.

This document walks the system in the order it runs: process startup, the sampling and
evaluation cycles, the alarm lifecycle, the telemetry path, and the failure handling — with
pointers to the code that implements each part.

## 1. Processes at a glance

```
                   10 Hz                  100 Hz (10 ms)                 1 Hz
 data/drive.csv ─► sensord ──MsgSend──► safetyd ──MsgSend──► uplink ──MQTT──► broker ──WS──► dashboard
   (replay)        fleetguard/sensord    fleetguard/safetyd     (JSON)      (mosquitto)      (browser)
```

| Process | Rate | Owns | Talks to |
|---|---|---|---|
| `sensord` | 10 Hz sample timer | the sensor source (CSV today) | answers GETs from `safetyd` |
| `safetyd` | 100 Hz safety loop | the rules, the alarm state, the timing metrics | pulls `sensord`, serves `uplink` |
| `uplink` | 1 Hz poll | the MQTT connection and the offline spool | pulls `safetyd`, publishes to the broker |

All three use QNX path-based name service (`name_attach`/`name_open`), so they can start in
any order and restart independently. The only inter-process path is synchronous message
passing; there is no shared memory and no lock crossing a process boundary.

```mermaid
flowchart LR
  CSV[data/drive.csv] -->|10 Hz tick| S[sensord]
  S -->|MsgSend GET, 5 ms deadline| D[safetyd 100 Hz loop]
  D -->|snapshot GET| U[uplink]
  U -->|PUBLISH telemetry + alarm| M[(mosquitto)]
  M -->|WS sub fleet/+/telemetry| W[dashboard]
  U -.->|broker down: spool| F[/tmp/fleetguard_buf.jsonl/]
```

## 2. Startup and steady state

1. **Broker** (host or target): `mosquitto -c broker/mosquitto.conf` listens on MQTT 1883 and
   WebSockets 9001 ([broker/mosquitto.conf](../broker/mosquitto.conf)).
2. **sensord** loads `data/drive.csv` (1200 rows at 10 Hz, columns `t,load,t0..t3,fuel,speed,lat,lon,fix`),
   attaches the name `fleetguard/sensord`, and arms a 100 ms repeating pulse timer
   ([sensord/sensord.c:70](../sensord/sensord.c#L70), [:82](../sensord/sensord.c#L82)).
3. **safetyd** locks its memory, raises its thread to `SCHED_FIFO` priority 50, starts the
   status-server thread at priority 40, creates its own channel and a 10 ms pulse timer
   ([safetyd/safetyd.c:174](../safetyd/safetyd.c#L174), [:189](../safetyd/safetyd.c#L189)).
4. **uplink** resolves `fleetguard/safetyd` (retrying once a second until it exists) and begins
   polling ([uplink/uplink.c:129](../uplink/uplink.c#L129)).

`scripts/run.sh` starts the three in this order with one-second gaps, co-locates `bin/` on
`PATH` for `mosquitto_pub`, and redirects `safetyd` stderr to `safetyd.log`
([scripts/run.sh:10](../scripts/run.sh#L10)).

The name service makes that ordering a convenience rather than a requirement: `safetyd`
re-resolves `sensord` every 100 ticks while disconnected, and `uplink` re-resolves `safetyd`
every second, so any process can come up late or come back after a crash.

## 3. sensord — the sensor-facing process

*Source of truth: [sensord/sensord.c](../sensord/sensord.c).*

Today `sensord` is a replay source. It parses the CSV once into an array of
`fg_sample_t`, then advances one row per 10 Hz tick, wrapping at the end so the drive loops
([sensord/sensord.c:100](../sensord/sensord.c#L100)). Each tick stamps the sample:

- `seq` increments with every new sample — this is the freshness mark `safetyd` uses to tell a
  new reading from a repeated poll;
- `t_ns` is `CLOCK_MONOTONIC` at sample time — this is the clock origin for the
  sample-to-alarm latency.

It then serves reads: a `FG_MSG_GET` message is answered with the current sample copied into
the reply ([sensord/sensord.c:120](../sensord/sensord.c#L120)). `_IO_CONNECT` messages are
acknowledged so `name_open` works, and any other request gets `ENOSYS`. The process holds no
state about consumers — a consumer that never connects, or dies, changes nothing here.

This is the one place real hardware plugs in: replace the tick branch that advances `idx`
with reads from the sensors and fill the same struct. Everything downstream is unchanged.

## 4. safetyd — the real-time safety loop

*Source of truth: [safetyd/safetyd.c](../safetyd/safetyd.c).*

`safetyd` is the core of the design: a time-triggered cyclic executive, not an
event-driven pipeline.

### 4.1 The cycle

One pulse, one cycle of work, nothing else
([safetyd/safetyd.c:211](../safetyd/safetyd.c#L211)):

1. read `CLOCK_MONOTONIC`, compare with the previous tick and record the absolute deviation
   from 10 ms into the jitter histogram;
2. if not connected, try to resolve `sensord` (only every 100 ticks, so a missing peer costs
   one lookup per second, not 100);
3. fetch one sample with a 5 ms send/reply deadline;
4. if the sequence number is new, run the rules, then publish the new sample into the shared
   status under the mutex;
5. expire alarms whose hold deadlines passed; increment the tick counter.

The order matters: the loop evaluates and raises alarms **before** any network or status work,
and it never logs from inside the cycle except on an alarm edge.

### 4.2 Why the mechanics are what they are

- **Pulse-driven timer, not `sleep()`**: `timer_create` with `SIGEV_PULSE_INIT` posts a pulse to
  the process's own channel; `MsgReceivePulse` blocks until the next one. A sleeping loop drifts
  by the body's runtime; this one wakes on a monotonic schedule and the deviation is measured,
  not assumed.
- **`mlockall(MCL_CURRENT | MCL_FUTURE)` + `SCHED_FIFO` priority 50**
  ([:174](../safetyd/safetyd.c#L174)): no page faults and no preemption from ordinary work.
  If the process is not root, `pthread_setschedparam` fails and the daemon says so on stderr
  but keeps running at normal priority — the demo runs it as root.
- **Reply deadline, not a blocking call** ([:163](../safetyd/safetyd.c#L163)): before every
  send, `TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, …)` installs a
  5 ms timeout. A dead or stalled `sensord` returns an error instead of freezing the loop.
- **Freshness by sequence number** ([:224](../safetyd/safetyd.c#L224)): the loop polls ten times
  per produced sample; only a changed `seq` advances the rules and the history ring.
- **Failure counting** ([:232](../safetyd/safetyd.c#L232)): 50 consecutive failures (500 ms)
  means the sensor is gone. The daemon publishes `sensor_ok = 0`, raises `SENSOR_FAIL`, drops
  the connection, and goes back to re-resolving the name once a second. A single successful
  fetch clears the liveness alarm immediately and resets the counter.

### 4.3 The rules

Thresholds live in [common/fleet.h:22](../common/fleet.h#L22); the checks are in
`check_rules` ([safetyd/safetyd.c:67](../safetyd/safetyd.c#L67)).

| Alarm | Test on each new sample | Notes |
|---|---|---|
| `OVERLOAD` | `load > 18000 kg` on 3 consecutive samples | small counter, reset on any sample under the limit |
| `BLOWOUT` | any tire `< 5.0 bar`, or more than `1.0 bar` below its value 2 s (20 samples) ago | window only checked once the ring holds 2 s of history |
| `FUEL_THEFT` | fuel more than `5 %` below its value 30 s (300 samples) ago while speed `< 5 km/h` | window only checked once the ring holds 30 s |
| `LOST_VEHICLE` | the `fix` bit has been 0 for over 30 s | `last_fix` starts at process start |
| `SENSOR_FAIL` | 50 consecutive failed fetches (500 ms) | not a data rule; see 4.2 |

The ring is `HIST_LEN = 30 * 10 + 1` samples ([common/fleet.h](../common/fleet.h));
`back(n)` turns "n samples ago" into one modulo index
([safetyd/safetyd.c:62](../safetyd/safetyd.c#L62)). Because the loop only writes on a new
sequence number, each slot is a distinct reading and the window stays 30 seconds of real
drive time. Windowed rules are gated on `ring_n` so they never compare against slots that
have not been filled yet.

### 4.4 The alarm lifecycle

An alarm is an episode, not a boolean ([safetyd/safetyd.c:42](../safetyd/safetyd.c#L42)):

- **Raise once.** If the bit is clear, set it, increment `alarm_count`, record the
  sample-to-alarm latency, and log one line to stderr. Repeated true cycles do not re-log.
- **Hold.** Every true evaluation pushes `hold_until[bit]` 10 s out; `expire_alarms` clears bits
  whose deadline has passed ([safetyd/safetyd.c:111](../safetyd/safetyd.c#L111)). The result is
  that the alarm disappears 10 s after the condition was last true, which keeps it visible long
  enough to be noticed.
- **Immediate clear for liveness.** `SENSOR_FAIL` is the exception: any successful fetch clears
  it directly ([:223](../safetyd/safetyd.c#L223)), because "the sensor is back" should not wait
  out a hold.
- **Edge detection downstream.** `alarm_count` only grows. A consumer polling once a second can
  compare the count with the previous value and learn that an alarm happened even if it is
  already gone ([uplink/uplink.c:162](../uplink/uplink.c#L162)).

### 4.5 Serving status without entering the cycle

A second thread at priority 40 attaches `fleetguard/safetyd` and answers `FG_MSG_GET` with a
copy of the status struct taken under the mutex
([safetyd/safetyd.c:132](../safetyd/safetyd.c#L132)). The cycle only takes the same mutex
around individual field updates — never around formatting, IPC or I/O — so the critical
section is a few assignments. Consumers pull; nothing is pushed to them, and a slow or absent
consumer cannot delay the loop.

## 5. uplink — telemetry and offline spool

*Source of truth: [uplink/uplink.c](../uplink/uplink.c).*

Once a second, `uplink` resolves `fleetguard/safetyd`, sends `FG_MSG_GET`, and receives the
status snapshot. It builds one JSON object and publishes it with `mosquitto_pub -q 1 -s`
(stdin payload), so the MQTT client is a subprocess rather than a library dependency
([uplink/uplink.c:38](../uplink/uplink.c#L38)). Broker host and truck id are validated
against a safe alphabet before they reach the shell command
([uplink/uplink.c:25](../uplink/uplink.c#L25)).

Payload fields:

```json
{"ts":1700000000,"truck":"T1","load":12250,
 "tire":[8.40,8.50,8.50,8.50],"fuel":78.0,"speed":60,
 "lat":45.4,"lon":-75.7,"fix":1,
 "alarms":["OVERLOAD"],"jitter_max_us":812,
 "hist":[3754,3171,1959,1157,500,809],
 "latency_us":[9002,1276,7263,0,0],"ticks":11350}
```

- `alarms` is the active mask rendered as names; `latency_us` is per alarm, in the order
  OVERLOAD, BLOWOUT, FUEL_THEFT, LOST_VEHICLE, SENSOR_FAIL;
- `hist` buckets interval error at `<100 µs`, `<250`, `<500`, `<1 ms`, `<2 ms`, `≥2 ms`;
- `ticks` is the loop's total cycle count.

**Two topics.** `fleet/<truck>/telemetry` is published every second. `fleet/<truck>/alarm`
is published only when `alarm_count` differs from the last count sent, and carries the same
full snapshot — one message is enough to redraw the dashboard.

**Offline spool.** Any message that cannot be published is appended to
`/tmp/fleetguard_buf.jsonl` as `topic|payload` ([:51](../uplink/uplink.c#L51)). The rules:

- the file is capped at 1 MiB; beyond the cap, new messages are dropped
  ([:54](../uplink/uplink.c#L54));
- before every fresh publish, an existing spool is drained oldest-first, stopping at the first
  failure and keeping the rest ([:61](../uplink/uplink.c#L61));
- survivors are written to a temp file and renamed over the spool, so a crash mid-drain leaves
  the backlog intact — at worst a message is delivered twice, never lost
  ([:82](../uplink/uplink.c#L82));
- fresh telemetry is only published directly when the spool is empty
  ([:86](../uplink/uplink.c#L86)), which preserves order.

## 6. Broker and dashboard

Mosquitto is configured for plain MQTT on 1883 and WebSockets on 9001, anonymous access, no
TLS ([broker/mosquitto.conf](../broker/mosquitto.conf)).

The dashboard ([dashboard/index.html](../dashboard/index.html)) is one HTML file using
mqtt.js over WebSocket. It subscribes to `fleet/+/telemetry` only
([dashboard/index.html:43](../dashboard/index.html#L43)) and on each message:

- sets four tiles (load, four tire pressures, fuel, GPS fix) and outlines a tile red when its
  alarm is active;
- lists the active alarms;
- shows the worst jitter and the six-bucket histogram as bars;
- lists the per-alarm latencies in microseconds;
- appends the GPS point to a track (last 600 points) and redraws a canvas map.

It shows what `safetyd` measured; it does not recompute rules or timing. It does not subscribe
to the alarm topic — that topic exists for subscribers (dashboards, alerting bridges) that want
edge notifications.

## 7. Failure model

| Failure | What happens | What is guaranteed |
|---|---|---|
| `sensord` dies or is absent | fetches fail; `SENSOR_FAIL` raised after 500 ms; name re-resolved every second | the loop keeps ticking; status still served; recovery clears the alarm immediately |
| `sensord` hangs | 5 ms reply timeout returns an error | one cycle never exceeds its budget by more than the deadline |
| `uplink` dies | nothing in `safetyd` changes | alarms still raised and logged; restart resumes polling and drains the spool |
| broker unreachable | publishes fail; messages append to the spool | safety loop and publisher never block; backlog replays in order |
| publisher crashes mid-drain | spool file is only replaced by rename at the end | backlog survives; duplicates possible, loss not |
| processes started in any order | name service resolves on retry | no startup ordering requirement |

## 8. Build, run, verify

**Build** (QNX SDP 8.0 with `qcc` on `PATH`; default target aarch64/Pi 4, x86_64 for QEMU):

```sh
source ~/qnx800/qnxsdp-env.sh
make                             # aarch64
make ARCH=gcc_ntox86_64          # x86_64 QEMU
```

`docker/build.sh` does the same in a container using an SDP 8.0 installed into a volume by
`docker/install-sdp.sh`; the installer and `docker/qnx.env` are gitignored
([docker/build.sh](../docker/build.sh)).

**Run** (broker on the host; daemons on the QNX target as root for `SCHED_FIFO`):

```sh
mosquitto -c broker/mosquitto.conf
sh scripts/run.sh <broker-ip> T1
tail -f safetyd.log
```

Open `dashboard/index.html` and connect to `ws://<broker-ip>:9001`.

**Host-side verification** (no QNX, no hardware):

```sh
python3 scripts/simulate.py      # or: make test
```

[scripts/simulate.py](../scripts/simulate.py) mirrors the rules over `drive.csv` and asserts
that each alarm first fires inside its documented window: OVERLOAD 10.0–11.0 s, BLOWOUT
25.0–26.5 s, FUEL_THEFT 55.0–58.5 s, LOST_VEHICLE 104.8–105.5 s. The replay guarantees all
four faults occur in every run.

## 9. Design rationale in one table

| Mechanism | Problem it answers |
|---|---|
| Time-triggered 100 Hz cycle over a 10 Hz source | judgment cadence independent of data arrival; silence itself becomes detectable |
| Reply deadline on every fetch | a dead or hung producer cannot block the cycle |
| Sequence-number freshness | repeated polls of one reading are one event |
| Failure counter + name re-resolution + direct clear | liveness fault is reported, recovery is immediate, restarts need no coordinator |
| 30 s sample ring | windows ("2 s", "30 s") with fixed memory; gated on fill level |
| Latched bits + per-alarm hold deadlines | one event per episode, visible after recovery |
| Monotonic raise counter | a once-a-second consumer sees edges between polls |
| Lower-priority snapshot server + short lock | consumers read consistent state without entering the cycle |
| Disk spool, drain-oldest-first, temp+rename | outages neither stall anything nor lose order; bounded storage |
| State topic + edge topic, same snapshot and spool | continuous view and reliable edges through one path |
| In-loop histogram, max and per-alarm latency in the snapshot | timing is measured without perturbing it and exported with the state |

## 10. Known limitations

- **Replay source.** `sensord` plays a recorded drive; the physical sensor path is not
  implemented yet. The interfaces to fill are in [common/fleet.h:33](../common/fleet.h#L33).
  Planned parts per the README: HX711 load cell, pressure sensors for tires, ultrasonic fuel
  level, NMEA GPS over serial. Note that a BMP280 (≈0.3–1.1 bar absolute) cannot cover tire
  pressures in the 2–8 bar range; use a higher-range transducer or TPMS hardware.
- **Truck-scale thresholds.** `18000 kg`, `5.0 bar`, `5 % / 30 s` are fixed constants for a
  loaded commercial truck; a bench rig needs either scaling or its own limits.
- **Publisher per message.** `uplink` spawns `mosquitto_pub` for each publish. That is fine at
  1 Hz plus alarm edges but is not a high-rate path.
- **No transport security.** Anonymous plaintext MQTT; TLS and authentication are future work.
- **At-least-once spool.** A crash between publish and rewrite can duplicate a message.
- **Emulated timing.** Jitter and latency measured under QEMU describe the emulator as much as
  the code; the point of the instrumentation is that regressions stay visible, not that the
  numbers are a hardware benchmark.
- **Dashboard scope.** It subscribes to telemetry only; the alarm topic is available to other
  consumers.

## 11. File map

| Path | Role |
|---|---|
| [common/fleet.h](../common/fleet.h) | sample/status structs, message id, thresholds, alarm bits |
| [sensord/sensord.c](../sensord/sensord.c) | 10 Hz source; serves the newest sample over message passing |
| [safetyd/safetyd.c](../safetyd/safetyd.c) | 10 ms loop, rules, alarm lifecycle, status server, metrics |
| [uplink/uplink.c](../uplink/uplink.c) | 1 Hz poll, JSON, MQTT publish, offline spool |
| [dashboard/index.html](../dashboard/index.html) | browser dashboard over MQTT/WebSocket |
| [broker/mosquitto.conf](../broker/mosquitto.conf) | MQTT 1883 + WebSocket 9001 |
| [data/drive.csv](../data/drive.csv), [data/gen_csv.py](../data/gen_csv.py) | 120 s replay containing all four faults |
| [scripts/run.sh](../scripts/run.sh) | starts the three daemons on the target |
| [scripts/simulate.py](../scripts/simulate.py) | host-side rule replay and assertion |
| [docker/build.sh](../docker/build.sh), [docker/install-sdp.sh](../docker/install-sdp.sh) | SDP 8.0 install and cross-build without a QNX host |
| [Makefile](../Makefile) | targets `all`, `test`, `clean` |
