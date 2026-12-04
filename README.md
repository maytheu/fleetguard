# FleetGuard

A mission-critical telemetry stack for a commercial truck, built on **QNX 8.0**.
Four sensor streams feed a **10 ms hard-real-time safety loop** that raises
alarms for overload, tire blowout, fuel theft and GPS loss. Telemetry is
published over MQTT and drawn live in a browser. A dead network link or a dead
sensor process cannot stall the safety loop.

**QNX Global Hackathon 2026 — Automotive category.**

![FleetGuard dashboard](docs/dashboard.png)

## Why QNX

The whole design leans on QNX-specific mechanisms rather than treating the OS as
a generic Linux substitute:

| QNX feature | Where | Why it matters |
|---|---|---|
| Synchronous message passing (`MsgSend`/`MsgReceive`/`MsgReply`) | `sensord` → `safetyd` → `uplink` | Bounded, kernel-mediated handoff with no shared locks between processes |
| Pulses + POSIX timers (`SIGEV_PULSE_INIT`, `timer_create`/`timer_settime`, `MsgReceivePulse`) | 10 Hz sampling, 100 Hz safety loop | Deterministic periodic wakeups counted in the jitter histogram |
| `SCHED_FIFO` + `mlockall` | `safetyd` | The safety thread runs above everything else and never page-faults |
| Path-based name service (`name_attach`/`name_open`) | all three daemons | Daemons attach late and restart independently |
| Per-process fault containment + `TimerTimeout(_NTO_TIMEOUT_REPLY)` | `safetyd` fetch loop | An unresponsive sensor service is detected within 500 ms; a reply timeout guarantees the loop never blocks |
| Offline buffering | `uplink` | Network loss never back-pressures the safety loop |

## Architecture

```
                   10 Hz                  100 Hz (10 ms)                 1 Hz
 data/drive.csv ─► sensord ──MsgSend──► safetyd ──MsgSend──► uplink ──MQTT──► broker ──WS──► dashboard
   (replay)        fleetguard/sensord    fleetguard/safetyd     (JSON)      (mosquitto)      (browser)
```

`safetyd` raises and logs alarms **before** any network work, and serves a status
snapshot (active alarms, sample-to-alarm latency, timer-jitter histogram, tick
count) to `uplink`. `uplink` publishes the same JSON every second and, if the
broker is unreachable, appends to a buffer file that is replayed oldest-first.

## Components

| Path | What |
|---|---|
| `common/fleet.h` | Shared sample/status structs, alarm bits, thresholds, IPC message id |
| `sensord/sensord.c` | Serves the newest sample over message passing; CSV replay at 10 Hz |
| `safetyd/safetyd.c` | 10 ms `SCHED_FIFO` loop, rule engine, jitter histogram, status server |
| `uplink/uplink.c` | Polls `safetyd`, publishes JSON over MQTT, buffers when offline |
| `broker/mosquitto.conf` | Mosquitto on MQTT 1883 + WebSocket 9001 |
| `dashboard/index.html` | Browser dashboard (mqtt.js over WebSocket) |
| `data/drive.csv`, `data/gen_csv.py` | 120 s replay loop containing all four faults |
| `scripts/run.sh` | Starts the three daemons on the target |
| `scripts/simulate.py` | Host-side replay of the rules for data/CI validation |

## Build

Requires **QNX SDP 8.0** (free via QNX Everywhere) with the environment sourced
so `qcc` is on `PATH`:

```sh
source ~/qnx800/qnxsdp-env.sh      # path depends on your install
make                               # aarch64 (Raspberry Pi 4)
make ARCH=gcc_ntox86_64            # x86_64 QNX VM / QEMU
```

Binaries land in `bin/`. The daemons run on any QNX 8.0 target, including a QEMU
VM, so no special hardware is required for the replay demo.

### Build in Docker (no QNX host)

QNX SDP 8.0 ships a Linux-host toolchain, so you can cross-compile in a
container. You still need a free myQNX account with QNX 8.0 access and the
QNX Software Center installer (both account-gated):

```sh
cp docker/qnx.env.example docker/qnx.env     # fill in credentials + license key
bash docker/install-sdp.sh                   # install SDP 8.0 into a volume
bash docker/build.sh                         # -> bin/{sensord,safetyd,uplink}
```

See [docker/README.md](docker/README.md). This only builds the binaries; running
them still needs a QNX 8.0 target or QEMU.

`uplink` publishes through the `mosquitto_pub` client, so Mosquitto client tools
must be on the target's `PATH` (or swap the `publish()` body for your MQTT
library).

## Run

On a machine with Mosquitto (host or target):

```sh
mosquitto -c broker/mosquitto.conf          # MQTT :1883, WebSocket :9001
```

On the QNX target, from the repo root, as root (for `SCHED_FIFO`):

```sh
sh scripts/run.sh <broker-ip> T1
tail -f safetyd.log                          # alarms appear here, even if uplink is dead
```

Then open `dashboard/index.html` in a browser; the broker field defaults to
`ws://localhost:9001`.

## Safety rules (10 ms loop)

| Replay time | Fault in the data | Alarm |
|---|---|---|
| 10–18 s | Load exceeds 18 t for 3 samples | `OVERLOAD` |
| 25 s | Tire 3 drops 5.5 bar in 1 s | `BLOWOUT` |
| 55–58 s | Fuel drops 8 % while stopped | `FUEL_THEFT` |
| 75–110 s | No GPS fix (alarm after 30 s) | `LOST_VEHICLE` |
| — | No sample for 500 ms | `SENSOR_FAIL` |

An alarm is held for 10 s after its condition clears. `SENSOR_FAIL` clears as
soon as samples resume.

## Verification

What is checked in this repo without QNX or hardware:

```sh
$ python3 scripts/simulate.py          # or: make test
drive.csv: 1200 samples, 119.9 s

alarm          first fire   window            result
OVERLOAD            10.2s   10.0-11.0s        PASS
BLOWOUT             25.2s   25.0-26.5s        PASS
FUEL_THEFT          56.7s   55.0-58.5s        PASS
LOST_VEHICLE       105.0s   104.8-105.5s      PASS

RESULT: PASS
```

`scripts/simulate.py` mirrors the `safetyd` rules and asserts the replay data
triggers every alarm inside its documented window. The dashboard was also
exercised end-to-end against a Mosquitto-compatible broker with payloads
identical to `uplink.c`; `docs/dashboard.png` is that live capture (alarms,
GPS track, jitter histogram and per-alarm latency all populated).

The QNX daemons themselves are C sources built with the QNX SDP; build and run
them with the commands above on a QNX host or VM.

## 3-minute demo script

1. **0:00** Start broker, `scripts/run.sh`, open the dashboard.
2. **0:20** `tail -f safetyd.log`. As the replay crosses 10 s, `OVERLOAD` fires;
   the tile turns red and the alarm list updates in the browser.
3. **0:50** The tire drop at 25 s raises `BLOWOUT` (watch the 10 ms loop and the
   jitter histogram stay flat).
4. **1:20** Fuel theft at 55 s, then GPS loss at 75 s raises `LOST_VEHICLE` after
   the 30 s grace period.
5. **1:50** **Isolation:** `kill` the `uplink` process. `safetyd.log` keeps
   emitting alarms; the safety loop is untouched.
6. **2:20** Restart `uplink`. Buffered messages flush to the broker oldest-first.
7. **2:40** Show the per-alarm latency numbers and the jitter histogram (the
   10 ms loop's own deviation), then wrap up.

## Real sensors

Replace the tick branch in `sensord/sensord.c` with real reads; the rest of the
pipeline is unchanged:

| Field | Sensor |
|---|---|
| `load_kg` | HX711 load cell |
| `tire_bar[4]` | BMP280 pressure sensors |
| `fuel_pct` | ultrasonic level sensor |
| `lat`, `lon`, `fix` | NMEA GPS over serial |

## License

MIT — see [LICENSE](LICENSE).
