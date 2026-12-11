# VSPPS: COVESA vehicle signals on a PPS-compatible QNX 8.0 broker

Run PPS-style clients on QNX SDP 8.0, which ships no PPS server: a small resource-manager broker for COVESA vehicle
signals that can refuse writes breaking the VSS spec, and a monitor at higher priority that catches out-of-range
values, impossible jumps and silent or starved publishers.

QNX SDP 8.0 from QNX Everywhere installs no `pps` server. VSPPS provides one, `vsbrokerd`, as a QNX resource manager
that serves `/pps` with the PPS text format and the options listed in the compatibility table below. VSPPS puts
[COVESA Vehicle Signal Specification](https://covesa.github.io/vehicle_signal_specification/) (VSS) signals on it
and adds five parts:
- C tables generated from the VSS spec, with range, publish rate and maximum rate of change per signal
- a real-time publisher driven by a QNX pulse timer
- strict mode (`vsbrokerd -s vss`): the broker checks every write against the same table and refuses one with an
  unknown attribute, a wrong type or an out-of-range value, so no subscriber ever reads it
- `vss_guard`, a separate process that checks every update against those limits and raises alerts
- a browser cockpit that can write only to actuators

> QNX hackathon category: Automotive & Mobility. Target: QNX SDP 8.0, x86_64, in QEMU; raw logs in
> [`docs/target-logs/`](docs/target-logs/). Toolchain: qcc (gcc 12.2) from QNX SDP 8.0. Host tools: Python 3.11.
> Licence: MIT. Status: [`IMPLEMENTED_VS_SIMULATED.md`](IMPLEMENTED_VS_SIMULATED.md).

![VSPPS architecture](tutorial/img/architecture.svg)

```
 spec/vss_subset.json ──► vspps gen (host, Python) ──► target/generated/vss_signals.{h,c} + PPS_LAYOUT.md
                                                             │ compiled into every target program
 ┌────────────────────────────── QNX 8.0 (QEMU) ─────────────┴─────────────────────────────────────┐
 │  vss_feeder (SCHED_FIFO 40)          vsbrokerd   /pps/vss/                                         │
 │   timer_create(SIGEV_PULSE) ──► MsgReceivePulse()   Vehicle            Speed:n:48.3  _ts:n:...     │
 │   vehicle model, 100 Hz tick ──write()──────────►   Vehicle.Powertrain.TractionBattery ...         │
 │                                                     Vehicle.Cabin.HVAC.Station.Row1.Driver (actuator)
 │  vss_guard (supervisor prio 45) ◄──read .all?wait,delta──┤   VSPPS.Alerts / Latency / Feeder / Control
 │   range · rate-of-change · type · STALE · latency stats ──write()──►                               │
 │   slog2 buffer "vss_guard"                                                                         │
 │  vss_gateway  ◄──read .all?wait,delta──┘   HTTP :8080  /api/spec /api/snapshot /api/stream (SSE)    │
 │               ──write() actuators only, range-checked──►                    POST /api/set /api/fault │
 └────────────────────────────────────────────────────────────────────────┬──────────────────────────┘
                                                                          ▼
                                                  web/index.html cockpit (any browser)
```

## Why this matters
- **Moving PPS code to SDP 8.0.** Code written against `/pps` can keep its file API on SDP 8.0 for the subset in
  the table below. This is tested with our clients and the shell, not with existing QNX 7.x applications. New code
  can use QNX's open-source QPP instead.
  The generated tables are plain C and work with either broker; the guard reads PPS text, so on QPP it would need
  a different reader.
- **Clients need no library.** The broker is a resource manager, so `open()`, `read()`, `write()`, `poll()` and the
  shell (`cat`, `echo`, `ls`) are the API. A blocked subscriber uses no CPU: `io_read` does not reply until a write
  brings new data (`_RESMGR_NOREPLY`, then `MsgReply`). QNX message passing runs the broker at the priority of the
  client it serves, so a low-priority writer delays the 100 Hz feeder by at most one short message.
- **A bus accepts whatever is written.** A faulty process can publish 400 km/h, publish an impossible jump or stop
  publishing. Two checks are generated from the same spec:
  - In strict mode, `vsbrokerd` refuses a write with an unknown attribute, a wrong type or a value outside the
    spec's range. `write()` fails with `EINVAL`, nothing is applied and no subscriber is woken.
  - `vss_guard` checks every update that gets through for range, rate of change and type, notices objects that go
    silent, and raises an alert through PPS, stdout and slog2. Rate and staleness need history, so they stay in the
    guard, which detects and reports them. A refused publisher shows up there as STALE.
  Strict mode is off by default (`VSPPS_STRICT=1 ./vspps.sh start` turns it on), so the fault demos show the
  guard catching every kind of fault.
- **Real-time behaviour.**
  - The feeder is driven by a QNX pulse timer at `SCHED_FIFO` priority, and every write is stamped (`_ts`). The
    guard measures publish-to-subscribe latency, and the feeder measures its own period jitter with `ClockCycles()`.
  - `target/scripts/rt_demo.sh` loads every CPU with lower-priority threads and shows the bus raising no alerts.
    Then it demotes the publisher below those threads; the guard, still running at 45, reports it as STALE.

## PPS compatibility of vsbrokerd
Behaviour follows the QNX SDP 7.1 *Persistent Publish/Subscribe Developer's Guide*. "Tested" means covered by `target/tests/test_broker_target.c` on QNX 8.0. VSPPS has not been run against
QNX's own `pps`.

| PPS feature | vsbrokerd | evidence |
|---|---|---|
| objects as files, `attr:enc:value` lines, `@name` header | yes | tested |
| create an object with `open(O_CREAT)`, directories with `mkdir` | yes | tested |
| `?delta` (first read = state, then only changed attributes; identical writes are not changes) | yes | tested |
| `?wait` (blocking `read()`) | yes | tested, including two subscribers and signal -> `EINTR` |
| `.all` directory object | yes; in full mode one read can return several objects, where PPS returns one | tested |
| `poll()` / `select()` / `ionotify()` | yes, `POLLIN` when new data exists | `poll()` tested |
| `-attr` (delete attribute), `unlink` (`-@name` to subscribers) | yes | tested |
| `?nopersist` | accepted; vsbrokerd keeps everything in RAM anyway | tested |
| persistence across reboots (`pps -p`) | **no** | |
| `?f=` filters, `critical`, `notify=`, server objects, backlog purge | **no** | |
| refusing writes that break a schema (`-s vss`) | VSPPS addition, not in PPS | host unit tests; on QNX 8.0 in [log 08](docs/target-logs/08_strict_mode.txt) |

## Repository layout
| path | what |
|---|---|
| `spec/vss_subset.json` | 23-signal VSS tree in the vss-tools JSON export layout, plus `x-vspps-rate-hz` / `x-vspps-max-rate` extensions |
| `host/vspps/` | Python host tool: `lint`, `gen`, `mock`. PPS codec (`ppsfmt.py`), VSS loader/linter (`vss.py`), C generator (`codegen.py`). `sim.py` and `mock.py` mirror the C vehicle model and guard so the cockpit can be tried without QNX |
| `target/src/` | QNX programs in C: `vsbrokerd.c` (the broker), `vss_feeder.c`, `vss_guard.c`, `vss_gateway.c`, `cpu_hog.c`, plus the portable cores `broker_core.c`, `vss_policy.c` (strict mode), `ppsio.c`, `guard_core.c`, `vehicle_model.c` and the real-time layer `rt_qnx.c` |
| `target/generated/` | output of `vspps gen` (committed; a test fails if it is stale) |
| `target/scripts/` | on the target: `vspps.sh` (start/stop/status/watch; starts `vsbrokerd` when there is no `/pps`), `rt_demo.sh`. On Windows: `qnx-vm-setup.cmd` (mkqnximage image + SSH key), `qnx-qemu.cmd` (boot it headless in QEMU), `qemu-timer.ps1` (keeps QEMU on a 1 ms timer, started by `qnx-qemu.cmd`) |
| `target/tests/test_core.c` | host unit tests for the portable C (138 checks: broker core, strict-mode policy, PPS delta-mode behaviour, guard incl. publisher restarts, gateway) |
| `target/tests/test_broker_target.c` | on-target tests of the broker through POSIX calls (36 checks) and write-to-wake-up latency |
| `web/index.html` | cockpit: one file, no dependencies, served by `vss_gateway` or by the mock |
| `tutorial/` | codelab: *Build a vehicle signal bus on QNX 8.0* (Windows + QEMU) |
| `tools/check_c.py` | off-target C checks with zig's clang: runs the C unit tests, and compiles all programs with `-Wall -Wextra -Werror` |
| `docs/` | `TEST_REPORT.md` (commands and results) and `target-logs/` (raw ssh output from QNX 8.0) |

## 1. Try it without QNX (mock mode)
```
cd host
python -m vspps lint            # 23 signals in 17 PPS objects; 0 error(s)
python -m vspps mock            # http://127.0.0.1:8080/
```
The cockpit shows a yellow **MOCK MODE** badge. Every number on that page comes from a Python simulation on the
host. Use the fault-injection buttons to watch the guard react. The timing tiles in mock mode measure the Python
mock, not QNX; ignore them.

## 2. Build for QNX 8.0 and boot a target on Windows
Prerequisites: QNX SDP 8.0 through QNX Everywhere (free non-commercial licence:
https://qnx.software/en/developers/get-started/qnx-everywhere) and QEMU for Windows (official installer linked from
qemu.org). No WSL and no admin rights are needed for the VM. The [codelab](tutorial/vspps-pps-vehicle-signals.md)
walks through every step with real output. From `cmd` in the repository:
```
call %USERPROFILE%\qnx800\qnxsdp-env.bat     :: qcc, make, sh, mkqnximage on PATH
target\scripts\qnx-vm-setup.cmd              :: mkqnximage x86_64 image + SSH key + ssh config in build\vm
start "" /b target\scripts\qnx-qemu.cmd      :: boot headless (TCG); ssh on 127.0.0.1:2222, cockpit on :18080
cd target
make                                         :: -> build/x86_64/{vsbrokerd,vss_feeder,vss_guard,vss_gateway,cpu_hog}
make ARCH=aarch64le                          :: Raspberry Pi 4/5 (built, not run)
make install TARGET=qnxvm SSH_OPTS="-F ../build/vm/key/ssh_config"
```
`qnx-qemu.cmd` puts `build\sdl3` first on `PATH`: the December 2026 QEMU Windows builds ship sdl2-compat without
`SDL3.dll`, so copy the official `SDL3.dll` (github.com/libsdl-org/SDL releases) there, or set `SDL3_DIR`.
It also starts `qemu-timer.ps1`: Windows 11 gives a process without a visible window the default 15.6 ms timer, which
slowed the guest's 100 Hz feeder to 64 Hz in our runs; the script opts the QEMU process out of that throttling
(`SetProcessInformation`, no admin rights).
On Linux: `source ~/qnx800/qnxsdp-env.sh`, then the same `make` targets (`make install TARGET=root@<target-ip>`).

Built on 2026-12-11 with QNX SDP 8.0 (qcc, `ntox86_64-gcc` 12.2.0) on Windows 11: all five programs and the tutorial
programs build for x86_64 and aarch64le with `-Wall -Wextra -Werror`, zero warnings. `vss_guard` links
`libslog2.so.1`, `vss_gateway` links `libsocket.so.4`.

## 3. Run on the target
```
ssh -F build\vm\key\ssh_config qnxvm
cd /data/vspps
./vspps.sh start        # vsbrokerd (if /pps is absent), feeder (prio 40), guard (prio 45), gateway (:8080)
                        # VSPPS_STRICT=1 ./vspps.sh start: vsbrokerd refuses writes that break the VSS spec
./vspps.sh status       # processes, VSPPS.Feeder / Latency / Alerts objects
cat /pps/vss/Vehicle    # objects are plain files
./vspps.sh watch        # live stream of every change (cat /pps/vss/.all?wait,delta)
./rt_demo.sh            # 45 s real-time demonstration
slog2info -b vss_guard  # guard alerts in the QNX system log
./vspps.sh stop-all     # stop everything, including vsbrokerd
```
Open the cockpit at http://127.0.0.1:18080/ (QEMU forwards it to port 8080 in the VM; 8080 on Windows is often taken,
for example by Steam, and `set GW_PORT=<port>` before `qnx-qemu.cmd` changes it). The badge reads
**LIVE: QNX 8.0 target**. `VSPPS_BROKER=pps` makes `vspps.sh` use QNX's own `pps` server on images that have it
(untested); `VSPPS_BROKER=vsbrokerd` forces ours.

To record a demo: close heavy programs first (QEMU's emulated timing follows host load), boot with
`start "" /b target\scripts\qnx-qemu.cmd`, wait for `Startup complete` in `build\vm\output\qemu.out` (about 40 s),
then ssh in and run `/data/vspps/vspps.sh stop-all` for a clean start. Stop the VM with `qnx# shutdown`.

### Measured on QNX 8.0 (2026-12-11)
QNX 8.0 x86_64 image from `mkqnximage`, 4 vCPUs, QEMU 11.1.93 with software emulation (TCG) on a Windows 11 laptop.
These are emulator numbers. They vary between runs and with host load, so compare phases within one run, not with
hardware.

| run | result | log |
|---|---|---|
| broker tests (`test_broker_target`) | 36 passed, 0 failed; write to wake-up of a blocked `.all?wait,delta` reader, 1000 samples: p50 373 us, p99 522 us | [02](docs/target-logs/02_03_broker_tests_and_soak.txt) |
| full stack, 2-minute soak | 12,195 ticks at 100 Hz, 5 overruns, **0 alerts**; feeder jitter p50 520 us, p99 2.91 ms; publish-to-guard latency p50 355 us, p99 907 us; vsbrokerd 5 MB | [03](docs/target-logs/02_03_broker_tests_and_soak.txt) |
| `rt_demo.sh` phase 1, idle | 200 ticks in 2 s, jitter p99 2.90 ms, 0 alerts | [04](docs/target-logs/04_06_rt_demo_delta_faults.txt) |
| phase 2, one spinning thread per CPU at prio 9 | 200 ticks in 2 s, jitter p99 2.61 ms, 0 overruns, **0 alerts** | [04](docs/target-logs/04_06_rt_demo_delta_faults.txt) |
| phase 3, feeder demoted to prio 5 | feeder silent (no statistics update in 2 s); **20 STALE alerts** from the guard | [04](docs/target-logs/04_06_rt_demo_delta_faults.txt) |
| delta subscription to a steady object | first block has all four tyre pressures, later blocks only `_seq`/`_ts` | [05](docs/target-logs/04_06_rt_demo_delta_faults.txt) |
| fault injection | `tire_leak` -> RANGE, `speed_spike` -> RATE, `stale_steering` -> STALE after 254 ms (limit 250 ms); all in `slog2info`. Feeder restarts by `rt_demo.sh` raise no RATE alert (new publisher session, detected from `_seq`) | [06](docs/target-logs/04_06_rt_demo_delta_faults.txt) |
| gateway | snapshot served; actuator write accepted; `Vehicle.Speed` write refused (HTTP 400) | [07](docs/target-logs/07_gateway.txt) |
| strict mode (`VSPPS_STRICT=1`) | `Speed:n:400`, `Speed:n:fast` and an unknown attribute refused (`write()` fails); during `tire_leak` the stored pressure never drops below 150 kPa, the broker logs each refused write, and the guard reports the tyres STALE | [08](docs/target-logs/08_strict_mode.txt) |

Without `qemu-timer.ps1` the same image ran `rt_demo.sh` at 128 ticks in 2 s and a soak at jitter p50 5.6 ms. With the
Windows host busy (other programs at about 70% CPU), jitter p50 also rose to 5.5 ms with 16 overruns.

### How this relates to QPP (QNX POSIX PubSub)
QNX has open-sourced QPP (github.com/qnx/qnx-posix-publish-subscribe), also a file-system publish/subscribe resource
manager, with a Signal Service that generates signal files from a COVESA VSS v3 catalog. QPP is the official, more
general project. Summary from QPP's README (we have not built or benchmarked QPP):

| | QPP | VSPPS |
|---|---|---|
| broker | resource manager, its own file layout (value / control / metadata files per signal), generic pubsub mode, playback, message framework | `vsbrokerd`: resource manager that keeps the PPS text format and the options in the table above, for code written against `/pps` |
| VSS | generates the signal files from a VSS v3 catalog | `vspps lint` + `gen`: checks the spec and generates C tables with range, publish rate and max rate of change per signal |
| runtime checks | not its focus | optional write-time refusal in the broker (type, range, unknown attribute); separate monitor at higher priority: RANGE, RATE, TYPE, UNKNOWN, STALE (delta-aware heartbeat), latency statistics, slog2 |
| real-time demo | not its focus | pulse-timer feeder at `SCHED_FIFO` 40, CPU hogs on every CPU, priority-misconfiguration demo caught by the monitor |
| learning | developer docs | step-by-step codelab from a Windows PC to the running bus, with output recorded on QNX 8.0 |

## 4. Tests
```
python -m pip install -r host/requirements-dev.txt
python -m pytest host/tests          # 33 tests: codec, lint, codegen freshness, model, guard, PPS delta mode, mock HTTP/SSE API
python tools/check_c.py              # C unit tests (138 checks, incl. broker_core, strict mode) + -Werror compile of all target programs
                                     # + type-check of rt_qnx.c / slog2 / pps_pub.c against tools/qnx_stub (QNX 8.0 prototypes)
```
On the target: `target/tests/test_broker_target.c` (36 checks, see the codelab). Commands and results:
[`docs/TEST_REPORT.md`](docs/TEST_REPORT.md).

## Evidence of QNX use (for reviewers)
| QNX feature | where |
|---|---|
| Resource manager: `resmgr_attach(_RESMGR_FLAG_DIR)`, custom OCB, `io_open`/`io_read`/`io_write`/`io_notify`/`io_unblock`/`io_close`, `mknod` (mkdir) and `unlink` connect handlers, `_IO_XTYPE_READDIR`/`_IO_XTYPE_OFFSET` | `target/src/vsbrokerd.c` |
| Blocking reads without threads: `_RESMGR_NOREPLY` then `MsgReply()` from the write path; `poll()` via `iofunc_notify()` / `iofunc_notify_trigger()`; signals via `io_unblock` -> `EINTR` | `vsbrokerd.c` `io_read()`, `wake_subscribers()` |
| PPS-format objects, one per VSS branch, written with `write()` and `name:n:value` lines | `target/src/vss_feeder.c` main loop; `target/src/ppsio.c` |
| `.all` directory subscription with `?wait,delta` | `vss_guard.c` `reader()`, `vss_gateway.c` `pps_reader()` |
| `?delta` on a single object, polled each tick (actuator and fault control) | `vss_feeder.c` `drain()` |
| Actuator defaults written only when absent; live sensor objects opened `?nopersist` | `vss_feeder.c` `publish_defaults()` and object setup in `main()` |
| Write-time policy in the resource manager: `io_write` returns `EINVAL` for a write that breaks the VSS spec, before anything is applied | `vsbrokerd.c` `strict_check()`, `broker_core.c` `for_each_line()`, `vss_policy.c` |
| Delta semantics handled: each `_ts` block is a heartbeat for its object | `guard_core.c` `guard_touch_object()`, called from `vss_guard.c` `flush_block()` |
| Native channel + pulse timer: `ChannelCreate(_NTO_CHF_PRIVATE)`, `ConnectAttach`, `SIGEV_PULSE_INIT`, `timer_create`, `MsgReceivePulse` | `target/src/rt_qnx.c` `rt_timer_create()` / `rt_timer_wait()` |
| `ClockCycles()` + `SYSPAGE_ENTRY(qtime)->cycles_per_sec` jitter measurement | `rt_qnx.c`, `vss_feeder.c` |
| `SCHED_FIFO` priorities: guard supervisor (45) and reader (44) above the feeder (40); CPU hogs on every CPU at 9; demo of priority misconfiguration | `rt_qnx.c` `rt_set_priority()`, `vss_guard.c` `reader()`, `cpu_hog.c`, `scripts/rt_demo.sh` |
| slog2 system logging | `vss_guard.c` (`slog2_register`, `slog2f`) |
| qcc build for `gcc_ntox86_64` / `gcc_ntoaarch64le`, `-lsocket -lslog2` | `target/Makefile` |
| Raw output of all of the above running on QNX 8.0 | [`docs/target-logs/`](docs/target-logs/) |

## Documents
| document | what |
|---|---|
| [`tutorial/vspps-pps-vehicle-signals.md`](tutorial/vspps-pps-vehicle-signals.md) | codelab: from a Windows PC to the running bus on QNX 8.0 |
| [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md) | test commands and results, host and target |
| [`docs/target-logs/`](docs/target-logs/) | raw ssh output from the QNX 8.0 target |
| [`IMPLEMENTED_VS_SIMULATED.md`](IMPLEMENTED_VS_SIMULATED.md) | what was verified on QNX, what is simulated, what is not done |

## Limits
- VSPPS is a demonstration, not a safety-certified component. The monitor is an independent runtime check, not an ISO 26262 safety mechanism.
- `vsbrokerd` covers the PPS subset in the compatibility table. It keeps objects in RAM only and is single-threaded.
- Every object is world-writable: all objects share one attribute structure with mode 0666, and `/pps` is 0777. Any local process can publish any signal or inject a fault. Per-object permissions in `io_open` or a QNX security policy are future work.
- The gateway has no authentication. QEMU forwards it to 127.0.0.1 only; keep it on a private network.
- Strict mode checks type, range and known attributes only; rate of change and staleness are detected by the guard, not refused.
- All target numbers come from QEMU software emulation, not hardware. The aarch64le build has not been run.
- The vehicle is simulated; no CAN hardware is used. The VSS subset flattens the four tyre pressures into one branch (noted in the spec).
- Delta mode only reports values that changed, so `vss_guard` treats every `_ts`-stamped block as a heartbeat for its whole object (`guard_touch_object()`); otherwise a steady sensor would look stale.
- `rt_posix.c` exists only so the portable code can be tested off-target. The QNX build always uses `rt_qnx.c`.
- Demo video: link to be added after recording.
