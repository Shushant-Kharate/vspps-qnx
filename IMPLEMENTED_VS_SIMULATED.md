# Implemented vs simulated vs unverified

Status as of 2026-12-11. **The whole stack now builds with the real QNX SDP 8.0 qcc and has run on a QNX 8.0 x86_64
target** (an `mkqnximage` image in QEMU 11.1.93 with software emulation, on a Windows 11 laptop). Because SDP 8.0 ships
no `pps` server, the target runs our own PPS-compatible broker, `vsbrokerd`. Everything below says exactly how it
was checked. Commands and raw results: [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md).

## Verified on QNX 8.0 (QEMU x86_64, 4 vCPUs, TCG, 2026-12-11)
| item | result |
|---|---|
| `vsbrokerd` (resource manager at `/pps`) | `test_broker_target`: 36 passed, 0 failed. Covers mkdir/EEXIST, O_CREAT objects, full reads, small reads (1 byte at a time), `pread()`, all-or-nothing rejection of bad lines (EINVAL), `?delta` (first read = state, identical write = no data, changes only, `-attr`), EAGAIN on O_NONBLOCK, `poll()` POLLIN only when new, `?nopersist`, two `.all?wait,delta` subscribers blocking and both woken, signal -> EINTR, `unlink` -> `-@name`, `readdir` |
| broker wake-up latency | write to return of a blocked `.all?wait,delta` reader, 1000 samples: p50 141 us, p99 373 us, max 532 us |
| feeder, guard, gateway **unchanged** on vsbrokerd | `vspps.sh start` brings up all four; `pidin` shows the guard reader REPLY-blocked on vsbrokerd, and vsbrokerd at priority 40 by inheritance |
| 2-minute soak, host idle | 12,699 ticks, 0 overruns, **0 alerts**; jitter p50 500 us, p99 1.65 ms; guard latency p50 155 us, p99 455 us; vsbrokerd 5 MB RSS, about 8% of one vCPU. An earlier 131 s soak on the first broker build: also 0 alerts |
| `rt_demo.sh` | phase 1: 0 alerts (p99 1.59 ms); phase 2, 4 hog threads at prio 9: **0 alerts**, p99 1.77 ms, 0 overruns; phase 3, feeder at prio 5: **20 STALE alerts** |
| fault injection | `tire_leak` -> RANGE (140 kPa below min 150), `speed_spike` -> RATE, `stale_steering` -> STALE in 294 ms; all three also in `slog2info -b vss_guard` |
| gateway | `/api/snapshot`, SSE cockpit with LIVE badge in a browser via QEMU port forward; actuator write `{"ok":true}`; `Vehicle.Speed` write refused (`only actuators are writable`) |
| codelab | every `qnx#` and `cmd>` step run: shell publish/subscribe with `echo`/`cat`, `pps_pub`, `pps_sub` (ALERT at 400 km/h), full stack, faults, slog2, rt_demo, cockpit. The VM setup script was tested on a fresh folder: build image, boot, `make install`, start |
| `slay -f`, `pidin`, `slog2info -b`, `hogs`, `shutdown` | present on the image and behave as the scripts expect |

**Caveat on numbers.** QEMU's software emulation (TCG) runs the guest timer on Windows threads. With the Windows host
busy (other programs at about 70% CPU), the same stack showed feeder jitter p50 5.5 ms and 16 overruns in about
2 minutes. The numbers show phases relative to each other; they are not QNX hardware numbers. Windows Hypervisor
Platform (WHPX) acceleration was not used.

## Verified with the QNX SDP 8.0 toolchain (Windows 11 host)
| item | result |
|---|---|
| `make` (qcc, gcc 12.2.0) for x86_64 and aarch64le with `-Wall -Wextra -Werror` | all 5 programs build (vsbrokerd, vss_feeder, vss_guard, vss_gateway, cpu_hog), zero warnings |
| `tutorial/code/pps_pub.c`, `pps_sub.c`, `target/tests/test_broker_target.c` | build with qcc |
| linkage | `vss_guard`: libslog2.so.1; `vss_gateway`: libsocket.so.4 |

## Implemented and verified on the host (Windows 11, Python 3.11, zig 0.17 clang)
| item | how it was verified |
|---|---|
| Broker core (`target/src/broker_core.c`): object store, PPS parsing/rendering, per-subscriber deltas, `.all` with partial reads, deletion, listing | `target/tests/test_core.c` (part of 112 checks) |
| PPS text codec, Python (`host/vspps/ppsfmt.py`) | pytest: encode/decode, deltas, `+@`/`-@`, errors |
| PPS text codec, C (`target/src/ppsio.c`) and gateway write policy (`gateway_core.c`) | `test_core.c` |
| Guard behaviour under PPS delta mode | C and Python tests: 240 s healthy drive in delta mode gives 0 alerts; a silent object gives exactly 1 STALE; without the heartbeat, false STALE alerts (regression test) |
| VSS loader + linter + C generator | pytest; generated files checked for freshness |
| Vehicle model and guard rules (C and Python) | unit tests in both languages |
| Mock gateway (`vspps mock`) + cockpit | pytest exercises HTTP/SSE, actuator writes, refusals, fault -> STALE |

## Simulated (by design, also in the final demo)
- The **vehicle** is a model (`vehicle_model.c`): a 120 s EV drive cycle with first-order dynamics. No CAN bus or real ECU is involved.
- **Faults** are injected on purpose through `VSPPS.Control`.
- The **target** is QEMU with software emulation, not hardware.
- **Mock mode** (`vspps mock`) simulates the entire QNX side in Python. The cockpit labels it MOCK MODE. Never present mock footage as QNX footage.

## Not implemented or not verified
| item | note |
|---|---|
| QNX's own `pps` server | not in SDP 8.0 from QNX Everywhere, so VSPPS has **not** been run against it. The clients follow the PPS 7.1 documentation, and `vspps.sh` uses `pps` when present (`VSPPS_BROKER=pps`) |
| vsbrokerd persistence | objects live in RAM; actuator defaults are rewritten at each feeder start. No `?f=` filters, server objects, `critical`, backlog purge |
| aarch64le on hardware | builds with qcc; not run (no Raspberry Pi used) |
| timing on real hardware | not measured |
| QPP comparison | from QPP's README only; QPP was not built or benchmarked |
