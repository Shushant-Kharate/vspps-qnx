# VSPPS: COVESA Vehicle Signals on a PPS-compatible QNX broker

**A PPS-compatible vehicle-signal broker written as a QNX resource manager, for SDP 8.0 where PPS is no longer
shipped.** VSPPS maps the [COVESA Vehicle Signal Specification](https://covesa.github.io/vehicle_signal_specification/)
(VSS), which software-defined-vehicle stacks are standardising on, onto the **QNX Persistent Publish/Subscribe (PPS)**
file format and API. QNX SDP 8.0 from QNX Everywhere has no `pps` server, so VSPPS brings its own: `vsbrokerd`, a
single-threaded resource manager that serves `/pps` with the PPS text format, `?delta`, `?wait`, `.all`, `poll()` and
`?nopersist`. Every PPS client (ours, `cat`, `echo`) works against it unchanged, and against QNX's own `pps` where
that exists. On top of the broker VSPPS adds what a safety-relevant signal bus needs:
- generated typed tables
- a real-time publisher
- an independent guard that validates every update and detects stale sensors
- a browser cockpit that can write only to actuators

> QNX hackathon category: **Automotive & Mobility**. Target: **QNX SDP 8.0, x86_64 QEMU**, run on 2026-12-11 (status: [`IMPLEMENTED_VS_SIMULATED.md`](IMPLEMENTED_VS_SIMULATED.md)). Toolchain: **qcc (gcc 12 based) from QNX SDP 8.0**.
> Host tools: Python 3.11 (Windows, Linux or macOS). Licence: MIT.

```
 spec/vss_subset.json ──► vspps gen (host, Python) ──► target/generated/vss_signals.{h,c} + PPS_LAYOUT.md
                                                             │ compiled into every target program
 ┌────────────────────────────── QNX 8.0 (QEMU) ─────────────┴─────────────────────────────────────┐
 │  vss_feeder (SCHED_FIFO 40)          vsbrokerd   /pps/vss/                                         │
 │   timer_create(SIGEV_PULSE) ──► MsgReceivePulse()   Vehicle            Speed:n:48.3  _ts:n:...     │
 │   vehicle model, 100 Hz tick ──write()──────────►   Vehicle.Powertrain.TractionBattery ...         │
 │                                                     Vehicle.Cabin.HVAC.Station.Row1.Driver (actuator)
 │  vss_guard (supervisor prio 45) ◄──read .all?wait,delta──┤   VSPPS.Alerts / Latency / Feeder / Control
 │   range · rate-of-change · type · STALE · latency ──write()──►                                     │
 │   slog2 buffer "vss_guard"                                                                         │
 │  vss_gateway  ◄──read .all?wait,delta──┘   HTTP :8080  /api/spec /api/snapshot /api/stream (SSE)    │
 │               ──write() actuators only, range-checked──►                    POST /api/set /api/fault │
 └────────────────────────────────────────────────────────────────────────┬──────────────────────────┘
                                                                          ▼
                                                  web/index.html cockpit (any browser)
```

## Why this matters (and why QNX)
- **VSS is becoming the lingua franca of SDV.**
  - On Linux it needs a separate databroker daemon (KUKSA) with its own IPC.
  - On QNX a broker can be a **resource manager**: it owns a path, and clients use plain `open()`/`read()`/`write()`/`poll()`, or `cat` on the shell. No client library, no extra IPC. PPS was that broker until SDP 8.0 stopped shipping it; `vsbrokerd` restores the same API in about 800 lines of C.
  - A blocked subscriber costs nothing: `io_read` simply does not reply until a write brings news (`_RESMGR_NOREPLY`, then `MsgReply`). QNX message passing makes the broker run at the priority of the client it serves, so a low-priority writer cannot hold up the 100 Hz feeder.
- **A raw bus is not a safe bus.** Nothing stops a buggy ECU process from publishing 240 km/h for 100 ms, or simply going silent. VSPPS generates the limits from the spec (range, max rate of change, publish rate). `vss_guard` enforces them in a separate process, at a higher priority than the publishers. It reports through PPS, stdout and slog2.
- **Timing is part of the contract.**
  - The feeder is driven by a QNX pulse timer at `SCHED_FIFO` priority, and every write is stamped (`_ts`). The guard measures end-to-end publish-to-subscribe latency, and the feeder measures its own period jitter with `ClockCycles()`.
  - `target/scripts/rt_demo.sh` shows that CPU hogs at lower priority do not disturb the bus.
  - It also shows the opposite case: a mis-prioritised publisher starves, and the guard (still running) catches it as STALE.

## Repository layout
| path | what |
|---|---|
| `spec/vss_subset.json` | 23-signal VSS tree in the vss-tools JSON export layout, plus `x-vspps-rate-hz` / `x-vspps-max-rate` extensions |
| `host/vspps/` | Python host tool: `lint`, `gen`, `mock`, `decode`. Contains the PPS codec (`ppsfmt.py`), VSS loader/linter (`vss.py`), C generator (`codegen.py`), vehicle model + guard (`sim.py`) and a host mock of the whole target (`mock.py`) |
| `target/src/` | QNX programs in C: `vsbrokerd.c` (the broker, a resource manager), `vss_feeder.c`, `vss_guard.c`, `vss_gateway.c`, `cpu_hog.c`, plus the portable cores `broker_core.c`, `ppsio.c`, `guard_core.c`, `vehicle_model.c` and the real-time layer `rt_qnx.c` |
| `target/generated/` | output of `vspps gen` (committed; a test fails if it is stale) |
| `target/scripts/` | on the target: `vspps.sh` (start/stop/status/watch; starts `vsbrokerd` when there is no `/pps`), `rt_demo.sh` (real-time demonstration). On Windows: `qnx-vm-setup.cmd` (mkqnximage image + SSH key), `qnx-qemu.cmd` (boot it headless in QEMU) |
| `target/tests/test_core.c` | host unit tests for the portable C (112 checks: broker core, PPS delta-mode behaviour, guard, gateway) |
| `target/tests/test_broker_target.c` | on-target tests of the broker through POSIX calls (36 checks) and write-to-wake-up latency |
| `web/index.html` | cockpit: one file, no dependencies, served by `vss_gateway` or by the mock |
| `tutorial/` | codelab: *Build a vehicle signal bus on QNX 8.0* (Windows + QEMU, every step run on 2026-12-11) |
| `tools/check_c.py` | off-target C checks with zig's clang: runs the C unit tests, and compiles all programs with `-Wall -Wextra -Werror` |
| `docs/TEST_REPORT.md` | test commands and results, on the host and on QNX 8.0 |

## 1. Try it in 1 minute without QNX (mock mode)
```
cd host
python -m vspps lint            # 23 signals in 17 PPS objects; 0 error(s)
python -m vspps mock            # http://127.0.0.1:8080/
```
The cockpit shows a yellow **MOCK MODE** badge. Every number on that page comes from a Python simulation on the host, not from QNX. Use the fault-injection buttons to watch the guard react. Timing numbers in mock mode are Windows/Linux numbers and are shown for contrast only.

## 2. Build for QNX 8.0 and boot a target on Windows
Prerequisites: QNX SDP 8.0 through **QNX Everywhere** (free non-commercial licence:
https://qnx.software/en/developers/get-started/qnx-everywhere) and QEMU for Windows (official installer linked from
qemu.org). No WSL and no admin rights are needed for the VM. The [codelab](tutorial/vspps-pps-vehicle-signals.md)
walks through every step with real output. From `cmd` in the repository:
```
call %USERPROFILE%\qnx800\qnxsdp-env.bat     :: qcc, make, sh, mkqnximage on PATH
target\scripts\qnx-vm-setup.cmd              :: mkqnximage x86_64 image + SSH key + ssh config in build\vm
start "" /b target\scripts\qnx-qemu.cmd      :: boot headless (TCG); ssh on 127.0.0.1:2222, cockpit on :18080
cd target
make                                         :: -> build/x86_64/{vsbrokerd,vss_feeder,vss_guard,vss_gateway,cpu_hog}
make ARCH=aarch64le                          :: Raspberry Pi 4/5
make install TARGET=qnxvm SSH_OPTS="-F ../build/vm/key/ssh_config"
```
`qnx-qemu.cmd` puts `build\sdl3` first on `PATH`: the December 2026 QEMU Windows builds ship sdl2-compat without
`SDL3.dll`, so copy the official `SDL3.dll` (github.com/libsdl-org/SDL releases) there, or set `SDL3_DIR`.
On Linux: `source ~/qnx800/qnxsdp-env.sh`, then the same `make` targets (`make install TARGET=root@<target-ip>`).

**Verified 2026-12-11** with QNX SDP 8.0 (qcc, `ntox86_64-gcc` 12.2.0) on Windows 11: all five programs and the
tutorial programs build for x86_64 and aarch64le with `-Wall -Wextra -Werror`, zero warnings. `vss_guard` links
`libslog2.so.1`, `vss_gateway` links `libsocket.so.4`. If the guard ever fails to link `libslog2`, use
`make VSPPS_NO_SLOG2=1`.

## 3. Run on the target
```
ssh -F build\vm\key\ssh_config qnxvm
cd /data/vspps
./vspps.sh start        # vsbrokerd (if /pps is absent), feeder (prio 40), guard (prio 45), gateway (:8080)
./vspps.sh status       # processes, VSPPS.Feeder / Latency / Alerts objects
cat /pps/vss/Vehicle    # the bus is just files
./vspps.sh watch        # live stream of every change (cat /pps/vss/.all?wait,delta)
./rt_demo.sh            # 45 s real-time demonstration
slog2info -b vss_guard  # guard alerts in the QNX system log
./vspps.sh stop-all     # stop everything, including vsbrokerd
```
Open the cockpit at **http://127.0.0.1:18080/** (QEMU forwards it to port 8080 in the VM; 8080 on Windows is often
taken, for example by Steam, and `set GW_PORT=<port>` before `qnx-qemu.cmd` changes it). The badge reads
**LIVE: QNX 8.0 target**. `VSPPS_BROKER=pps` makes `vspps.sh` use QNX's own `pps` server on images that have it;
`VSPPS_BROKER=vsbrokerd` forces ours.

### Recording a demo
Close heavy programs first (QEMU's emulated timing follows host load). From the SDP `cmd`:
`start "" /b target\scripts\qnx-qemu.cmd`, wait for `Startup complete` in `build\vm\output\qemu.out` (about 40 s),
then `ssh -F build\vm\key\ssh_config qnxvm` and `/data/vspps/vspps.sh stop-all` for a clean start. Stop the VM with
`qnx# shutdown` or `PS> Stop-Process -Name qemu-system-x86_64`.

### Measured on QNX 8.0 (2026-12-11)
QNX 8.0 x86_64 image from `mkqnximage`, 4 vCPUs, QEMU 11.1.93 **software emulation (TCG)** on a Windows 11 laptop.
These are emulator numbers: they show the phases relative to each other, not what QNX does on hardware.

| run | result |
|---|---|
| broker target tests (`test_broker_target`) | 36 passed, 0 failed; write-to-wake-up of a blocked `.all?wait,delta` reader over 1000 samples: p50 141 us, p99 373 us |
| full stack, 2-minute soak (host idle) | 12,699 ticks at 100 Hz, 0 overruns, **0 alerts**; feeder jitter p50 500 us, p99 1.65 ms; publish-to-guard latency p50 155 us, p99 455 us; vsbrokerd 5 MB, about 8% of one vCPU |
| `rt_demo.sh` phase 1, idle | jitter p99 1.59 ms, 0 alerts |
| phase 2, one spinning thread per CPU at prio 9 | jitter p99 1.77 ms, 0 overruns, **0 alerts** |
| phase 3, feeder demoted to prio 5 | **20 STALE alerts** from the guard (supervisor at 45 keeps running) |
| fault injection | `tire_leak` -> RANGE, `speed_spike` -> RATE, `stale_steering` -> STALE in 294 ms (limit 250 ms); also in `slog2info` |
| gateway | snapshot and SSE stream live in the browser; actuator write accepted, `Vehicle.Speed` write refused |
| same stack with the Windows host busy (other programs at ~70% CPU) | feeder jitter p50 5.5 ms, 16 overruns in about 2 min: QEMU's emulated timer slows with the host. Use real hardware for timing claims |

### How this relates to QPP (QNX POSIX PubSub)
QNX has open-sourced **QPP** (github.com/qnx/qnx-posix-publish-subscribe), also a file-system publish/subscribe
resource manager, with a Signal Service that generates signal files from a COVESA VSS v3 catalog. QPP is the
official, more general project; VSPPS is a focused demo with different goals. Summary from QPP's README (we have not
built or benchmarked QPP):

| | QPP | VSPPS |
|---|---|---|
| broker | resource manager, its own file layout (value / control / metadata files per signal), generic pubsub mode, playback, message framework | `vsbrokerd`: resource manager that keeps the **PPS text format and options** (`attr:enc:value`, `?delta`, `?wait`, `.all`), so existing PPS clients and shell tools work unchanged |
| VSS | generates the signal files from a VSS v3 catalog | `vspps lint` + `gen`: checks the spec and generates C tables with **range, publish rate and max rate of change** per signal |
| runtime validation | not its focus | independent **guard** at higher priority: RANGE, RATE, TYPE, UNKNOWN, STALE (delta-aware heartbeat), latency, slog2 |
| real-time demo | not its focus | pulse-timer feeder at `SCHED_FIFO` 40, CPU hogs on every CPU, **priority-misconfiguration** demo caught by the guard |
| learning | developer docs | step-by-step **codelab** from a bare Windows PC to the running bus, every output recorded on QNX 8.0 |

## 4. Tests
```
python -m pip install -r host/requirements-dev.txt
python -m pytest host/tests          # 32 tests: codec, lint, codegen freshness, model, guard, PPS delta mode, mock HTTP/SSE API
python tools/check_c.py              # C unit tests (112 checks, incl. broker_core) + -Werror compile of all target programs
                                     # + type-check of rt_qnx.c / slog2 / pps_pub.c against tools/qnx_stub (QNX 8.0 prototypes)
```
On the target: `target/tests/test_broker_target.c` (36 checks, see the codelab). Full commands and results:
[`docs/TEST_REPORT.md`](docs/TEST_REPORT.md).

## Evidence of QNX use (for reviewers)
| QNX feature | where |
|---|---|
| Resource manager: `resmgr_attach(_RESMGR_FLAG_DIR)`, custom OCB, `io_open`/`io_read`/`io_write`/`io_notify`/`io_unblock`/`io_close`, `mknod` (mkdir) and `unlink` connect handlers, `_IO_XTYPE_READDIR`/`_IO_XTYPE_OFFSET` | `target/src/vsbrokerd.c` |
| Blocking reads without threads: `_RESMGR_NOREPLY` then `MsgReply()` from the write path; `poll()` via `iofunc_notify()` / `iofunc_notify_trigger()`; signals via `io_unblock` -> `EINTR` | `vsbrokerd.c` `io_read()`, `wake_subscribers()` |
| PPS-format objects, one per VSS branch, written with `write()` and `name:n:value` lines | `target/src/vss_feeder.c` main loop; `target/src/ppsio.c` |
| `.all` directory subscription with `?wait,delta` | `vss_guard.c` `reader()`, `vss_gateway.c` `pps_reader()` |
| `?delta` on a single object, polled each tick (actuator and fault control) | `vss_feeder.c` `drain()` |
| Actuator defaults written only when absent; live sensor objects opened `?nopersist` | `vss_feeder.c` `publish_defaults()` and object setup in `main()` (persistent with QNX `pps -p`; `vsbrokerd` keeps objects in RAM only) |
| Delta semantics handled: each `_ts` block is a heartbeat for its object | `guard_core.c` `guard_touch_object()`, called from `vss_guard.c` `flush_block()` |
| Native channel + pulse timer: `ChannelCreate(_NTO_CHF_PRIVATE)`, `ConnectAttach`, `SIGEV_PULSE_INIT`, `timer_create`, `MsgReceivePulse` | `target/src/rt_qnx.c` `rt_timer_create()` / `rt_timer_wait()` |
| `ClockCycles()` + `SYSPAGE_ENTRY(qtime)->cycles_per_sec` jitter measurement | `rt_qnx.c`, `vss_feeder.c` |
| `SCHED_FIFO` priorities: guard supervisor (45) and reader (44) above the feeder (40); CPU hogs on every CPU at 9; demo of priority misconfiguration | `rt_qnx.c` `rt_set_priority()`, `vss_guard.c` `reader()`, `cpu_hog.c`, `scripts/rt_demo.sh` |
| slog2 system logging | `vss_guard.c` (`slog2_register`, `slog2f`) |
| qcc build for `gcc_ntox86_64` / `gcc_ntoaarch64le`, `-lsocket -lslog2` | `target/Makefile` |
| Demo video timestamps | to be filled in after recording |

## Documents
| document | what |
|---|---|
| [`tutorial/vspps-pps-vehicle-signals.md`](tutorial/vspps-pps-vehicle-signals.md) | codelab: from a Windows PC to the running bus on QNX 8.0 |
| [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md) | test commands and results, host and target |
| [`IMPLEMENTED_VS_SIMULATED.md`](IMPLEMENTED_VS_SIMULATED.md) | exactly what was verified on QNX, what is simulated, what is not done |

## Limits and honest notes
- VSPPS is a demonstration, **not a safety-certified component**. "Guard" means an independent runtime monitor, not an ISO 26262 safety mechanism.
- `vsbrokerd` implements the part of PPS that VSPPS and typical clients use. It keeps objects in RAM only (no persistence across reboots), and has no `?f=` filters, server objects, `critical` option or backlog purge notices. It is single-threaded and not hardened against hostile clients beyond POSIX permissions on `/pps`. VSPPS has not been run against QNX's own `pps` (not available in SDP 8.0).
- All target numbers come from QEMU software emulation, not hardware.
- The vehicle is simulated; no CAN hardware is used. The VSS subset flattens the four tyre pressures into one branch (noted in the spec).
- The gateway has no authentication. Keep it on a private network (QEMU forwards it to 127.0.0.1 only); restricting writers with permissions or a security policy is future work.
- Delta mode only reports values that changed, so `vss_guard` treats every `_ts`-stamped block as a heartbeat for its whole object (`guard_touch_object()`); otherwise a steady sensor would look stale.
- `rt_posix.c` exists only so the portable code can be tested off-target. The QNX build always uses `rt_qnx.c`.
- See [`IMPLEMENTED_VS_SIMULATED.md`](IMPLEMENTED_VS_SIMULATED.md) for exactly what has been verified, and where.
