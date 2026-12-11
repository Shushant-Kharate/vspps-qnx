# Implemented vs simulated vs unverified

Status as of 2026-12-11. The stack builds with QNX SDP 8.0 qcc and runs on QNX 8.0 x86_64 in QEMU 11.1.93 (TCG) on
Windows 11 (an `mkqnximage` image). SDP 8.0 from QNX Everywhere installs no `pps` server, so the target runs our
PPS-compatible broker, `vsbrokerd`. Each item says how it was checked. Commands: [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md).
Raw ssh output: [`docs/target-logs/`](docs/target-logs/).

## Verified on QNX 8.0 (QEMU x86_64, 4 vCPUs, TCG, 2026-12-11)
Numbers are from the logged run in `docs/target-logs/` (one boot, QEMU started by `qnx-qemu.cmd` with `qemu-timer.ps1`).

| item | result |
|---|---|
| `vsbrokerd` (resource manager at `/pps`) | `test_broker_target`: 36 passed, 0 failed. Covers mkdir/EEXIST, O_CREAT objects, full reads, small reads (1 byte at a time), `pread()`, all-or-nothing rejection of bad lines (EINVAL), `?delta` (first read = state, identical write = no data, changes only, `-attr`), EAGAIN on O_NONBLOCK, `poll()` POLLIN only when new, `?nopersist`, two `.all?wait,delta` subscribers blocking and both woken, signal -> EINTR, `unlink` -> `-@name`, `readdir` |
| broker wake-up latency | write to return of a blocked `.all?wait,delta` reader, 1000 samples: p50 373 us, p99 522 us, max 939 us |
| feeder, guard and gateway on vsbrokerd, with no client code changed | `vspps.sh start` brings up all four; `pidin` shows the guard reader REPLY-blocked on vsbrokerd, and vsbrokerd at priority 40 by inheritance |
| 2-minute soak, host idle | 12,195 ticks, 5 overruns, 0 alerts; jitter p50 520 us, p99 2.91 ms; guard latency p50 355 us, p99 907 us; vsbrokerd 5 MB |
| `rt_demo.sh` | phase 1: 0 alerts, 200 ticks in 2 s; phase 2, 4 hog threads at prio 9: 0 alerts, 0 overruns, 200 ticks in 2 s; phase 3, feeder at prio 5: feeder silent, 20 STALE alerts. The three feeder restarts raise no RATE alert: the guard logs each object's new publisher session (`_seq` restarted) |
| delta subscription to a steady object | first block carries all four tyre pressures, later blocks only `_seq`/`_ts` |
| fault injection | `tire_leak` -> RANGE ("81 kPa below min 150" after 20 s), `speed_spike` -> RATE, `stale_steering` -> STALE after 254 ms (limit 250 ms); all three also in `slog2info -b vss_guard` |
| gateway | `/api/snapshot`; actuator write `{"ok":true}`; `Vehicle.Speed` write refused with HTTP 400; SSE cockpit with LIVE badge in a browser through the QEMU port forward |
| strict mode (`vsbrokerd -s vss`) | `Speed:n:400`, `Speed:n:fast` and `Sped:n:40` refused (`write()` fails, nothing stored), `Speed:n:42` accepted; with `tire_leak` the broker refuses every tyre write below 150 kPa and logs it, the stored pressure stays at or above 150, and the guard reports the tyres STALE |
| codelab | every `qnx#` and `cmd>` step run on 2026-12-11. The VM setup script was tested on a fresh folder: build image, boot, `make install`, start |
| `slay -f`, `pidin`, `slog2info -b`, `hogs`, `shutdown` | present on the image and behave as the scripts expect |

**Caveat on numbers.** QEMU's software emulation (TCG) runs the guest timer on Windows threads, so the numbers vary
between runs. Windows 11 gives a windowless process the default 15.6 ms timer; without `qemu-timer.ps1` the 100 Hz
feeder got 64 ticks a second and jitter p50 rose to 5.6 ms. With the Windows host busy (other programs at about 70% CPU), the same stack showed feeder jitter p50
5.5 ms and 16 overruns in about 2 minutes. Compare phases within one run; these are not QNX hardware numbers.
Windows Hypervisor Platform (WHPX) acceleration was not used.

## Verified with the QNX SDP 8.0 toolchain (Windows 11 host)
| item | result |
|---|---|
| `make` (qcc, gcc 12.2.0) for x86_64 and aarch64le with `-Wall -Wextra -Werror` | all 5 programs build (vsbrokerd, vss_feeder, vss_guard, vss_gateway, cpu_hog), zero warnings |
| `tutorial/code/pps_pub.c`, `pps_sub.c`, `target/tests/test_broker_target.c` | build with qcc |
| linkage | `vss_guard`: libslog2.so.1; `vss_gateway`: libsocket.so.4 |

## Implemented and verified on the host (Windows 11, Python 3.11, zig 0.17 clang)
| item | how it was verified |
|---|---|
| Broker core (`target/src/broker_core.c`): object store, PPS parsing/rendering, per-subscriber deltas, `.all` with partial reads, deletion, listing | `target/tests/test_core.c` (part of 138 checks) |
| Strict-mode policy (`vss_policy.c`) and the broker's write hook | `test_core.c` `test_strict()`: range, NaN, type, integer, unknown attribute, metadata skipped; a refused line refuses the whole write; other directories unchecked |
| Guard: a restarted publisher (`_seq` not increasing) starts a new session, so its reset values are not rated; in-session jumps still are | C `test_delta_mode()` and Python `test_publisher_restart_is_a_new_session` |
| PPS text codec, Python (`host/vspps/ppsfmt.py`) | pytest: encode/decode, deltas, `+@`/`-@`, errors |
| PPS text codec, C (`target/src/ppsio.c`) and gateway write policy (`gateway_core.c`) | `test_core.c` |
| Guard behaviour under PPS delta mode | C and Python tests: 240 s healthy drive in delta mode gives 0 alerts; a silent object gives exactly 1 STALE; without the heartbeat, false STALE alerts (regression test) |
| VSS loader + linter + C generator | pytest; generated files checked for freshness |
| Vehicle model and guard rules (C and Python) | unit tests in both languages |
| Mock gateway (`vspps mock`) + cockpit | pytest exercises HTTP/SSE, actuator writes, refusals, fault -> STALE |

## Simulated (by design, also in the final demo)
- The vehicle is a model (`vehicle_model.c`): a 120 s EV drive cycle with first-order dynamics. No CAN bus or real ECU is involved.
- Faults are injected on purpose through `VSPPS.Control`.
- The target is QEMU with software emulation, not hardware.
- Mock mode (`vspps mock`) simulates the entire QNX side in Python. The cockpit labels it MOCK MODE. Never present mock footage as QNX footage.

## Not implemented or not verified
| item | note |
|---|---|
| QNX's own `pps` server | not installed by SDP 8.0 from QNX Everywhere, so VSPPS has not been run against it. The clients follow the PPS 7.1 documentation, and `vspps.sh` uses `pps` when present (`VSPPS_BROKER=pps`) |
| vsbrokerd persistence | objects live in RAM; actuator defaults are rewritten at each feeder start. No `?f=` filters, server objects, `critical`, backlog purge |
| aarch64le on hardware | builds with qcc; not run (no Raspberry Pi used) |
| timing on real hardware | not measured |
| QPP comparison | from QPP's README only; QPP was not built or benchmarked |
