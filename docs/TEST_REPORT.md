# Test report

Run on 2026-12-11. Host: Windows 11, Python 3.11.9, pytest 9.2.0, zig 0.17.1 (its bundled clang via `pip install ziglang`), QNX SDP 8.0 qcc.
Target: QNX 8.0 x86_64 image from `mkqnximage`, 4 vCPUs, QEMU 11.1.93 with software emulation (TCG) on the same laptop. **Everything in the on-target section below ran on QNX 8.0**, on our broker `vsbrokerd` (SDP 8.0 has no `pps`).

## Commands (from the repo root)
```
python -m pip install -r host/requirements-dev.txt
python -m pytest host/tests -v
python tools/check_c.py
cd host && python -m vspps lint
```

## Results
| suite | result |
|---|---|
| `python -m pytest host/tests -v` | **32 passed** in 4.8 s (26 before this pass) |
| `python tools/check_c.py`, C unit tests (`target/tests/test_core.c`, native Windows build) | **112 passed, 0 failed** (75 before the broker; 41 before the first QA pass) |
| `python tools/check_c.py`, compile of `broker_core.c`, `vss_feeder`, `vss_guard`, `vss_gateway`, `cpu_hog`, `tutorial/code/pps_sub.c` for x86_64-linux-musl with `-Wall -Wextra -Werror` (POSIX `rt_posix.c`) | **OK** |
| `python tools/check_c.py`, type-check of `rt_qnx.c`, `vss_guard.c` with slog2, `tutorial/code/pps_pub.c` against `tools/qnx_stub` (QNX 8.0 prototypes) with `-Werror` | **OK** (new) |
| `python -m vspps lint` | `23 signals in 17 PPS objects; 0 error(s), 0 warning(s)` |
| manual: cockpit in a browser against `python -m vspps mock --port 8765` | MOCK MODE badge, **285 PPS events/s**, 0 alerts, steady 1 Hz signals show ages below 1 s (delta heartbeat works in the UI) |

## Real QNX SDP 8.0 build (2026-12-11, Windows 11, SDP at `C:\Users\Shushant\qnx800`)
```
cmd> call C:\Users\Shushant\qnx800\qnxsdp-env.bat
cmd> cd target
cmd> make clean && make CFLAGS="-O2 -g -Werror" && make ARCH=aarch64le CFLAGS="-O2 -g -Werror"
cmd> qcc -Vgcc_ntox86_64 -Wall -Wextra -Werror -o build/x86_64/pps_pub ../tutorial/code/pps_pub.c
cmd> qcc -Vgcc_ntox86_64 -Wall -Wextra -Werror -o build/x86_64/pps_sub ../tutorial/code/pps_sub.c
```
| item | result |
|---|---|
| toolchain | `ntox86_64-gcc (QNX8.0.0-...) 12.2.0`; qcc variants gcc_ntox86_64, gcc_ntoaarch64le |
| x86_64: vss_feeder, vss_guard, vss_gateway, cpu_hog | built, 0 warnings with `-Werror` (86528, 83920, 112048, 20496 bytes) |
| x86_64 and aarch64le: vsbrokerd, test_broker_target | built, 0 warnings with `-Werror` |
| aarch64le: same 4 programs | built, 0 warnings with `-Werror` |
| tutorial pps_pub.c, pps_sub.c (x86_64) | built, 0 warnings |
| dynamic libraries (`ntox86_64-readelf -d`) | vss_guard: libslog2.so.1, libm.so.3, libc.so.6, libgcc_s.so.1; vss_gateway: libsocket.so.4, libm.so.3, libc.so.6, libgcc_s.so.1 |
| bug found | `make CFLAGS=...` dropped the qcc variant and include paths (`fatal error: vss_signals.h`); fixed with `override CFLAGS +=` |
| on-target run | done, see below |

## On QNX 8.0 (QEMU, 2026-12-11)
Setup, all from Windows without WSL: QEMU for Windows installed from the official qemu.org link (SHA-512 checked
against the published `.sha512`); image built with `target\scripts\qnx-vm-setup.cmd` (mkqnximage); booted with
`target\scripts\qnx-qemu.cmd` (TCG, user network, ssh on 127.0.0.1:2222, cockpit on 127.0.0.1:18080). Binaries
installed with `make install TARGET=qnxvm SSH_OPTS="-F ../build/vm/key/ssh_config"`.

| test | result |
|---|---|
| `ls /pps`, `which pps` on the stock image | no `/pps`, no `pps` binary |
| `test_broker_target` (36 checks through POSIX calls) | **36 passed, 0 failed**; wake latency of a blocked `.all?wait,delta` reader, 1000 samples: p50 141 us, p99 373 us, max 532 us |
| `./vspps.sh start` | starts vsbrokerd, feeder (40f), guard (45f supervisor, 44f reader), gateway (10r); unchanged client code |
| 2-minute soak, host idle | 127 s, 12,699 ticks, 0 overruns, **0 alerts**; jitter p50 500 us, p99 1650 us, max 2534 us; guard latency p50 155 us, p99 455 us (35,028 samples); vsbrokerd 5060k, 8% of one vCPU |
| `rt_demo.sh` | phase 1: p99 1593 us, 0 alerts; phase 2 (4 hogs, prio 9): p99 1766 us, 0 overruns, **0 alerts**; phase 3 (feeder prio 5): **20 STALE alerts** |
| checklist 3: `cat "/pps/vss/Vehicle.Chassis.Tires?wait,delta"` | first block: all 4 pressures + `_seq`/`_ts`; later blocks only `_seq`/`_ts`, once a second (PPS delta behaviour reproduced) |
| faults | `tire_leak` -> RANGE `140 kPa below min 150`; `speed_spike` -> RATE; `stale_steering` -> STALE `no update for 294 ms (limit 250 ms)`; all in `slog2info -b vss_guard` |
| gateway | `/api/snapshot` JSON; `/api/set` HVAC -> `{"ok":true}`; `Vehicle.Speed` -> `only actuators are writable`; cockpit LIVE badge in a browser |
| host under load (other programs ~70% CPU) | jitter p50 5.5 ms, p99 6.6 ms, 16 overruns: QEMU TCG timing follows host load. Recorded so nobody quotes the idle numbers as typical |

Bugs found on the target and fixed (both now covered by `test_broker_target`):
- `ls /pps` printed nothing: QNX 8.0 `readdir()` sends `_IO_XTYPE_READDIR`, which `io_read` rejected. Now accepted.
- `grep` on an object found nothing, so `rt_demo.sh` counted 0 alerts in phase 3: toybox `grep` reads with `pread()` (`_IO_XTYPE_OFFSET`) and small buffers. Plain opens now have ordinary file semantics (offset, EOF, pread); `?delta`/`?wait` opens keep the rest of a rendering for the next small read. The first test run of the new check against the old binary failed it (35/36), as intended.

## Codelab walkthrough (2026-12-11, rewritten for Windows + QEMU)
| codelab step | result |
|---|---|
| 2 SDP / `qcc -V` | real output in the codelab |
| 3 QEMU for Windows | installed, hash verified; the build needed `SDL3.dll` (sdl2-compat), documented |
| 4 `qnx-vm-setup.cmd` | run twice, the second time in a fresh folder: image, key, ssh config |
| 5 boot + ssh | `Startup complete` in about 40 s; key login works; `Corrupted MAC` without the cipher/MAC settings, documented |
| 6 `make`, `make install`, vsbrokerd, `echo`/`cat`, `?wait,delta` | run; outputs in the codelab are the real ones |
| 7 lint / gen | run with Windows Python |
| 8-9 pps_pub / pps_sub | built with qcc, run on the target: ALERT printed for 400 km/h |
| 10 delta trap | output reproduced (checklist 3 above) |
| 11 full stack, faults, slog2 | run |
| 12 rt_demo | run (numbers above) |
| 13 cockpit | LIVE badge at 127.0.0.1:18080 |
| 14 inside the broker, `test_broker_target` | run |
| 15 mock mode | run in an earlier pass |
## Gaps found and tests added in this pass
| gap | new tests | bug found? |
|---|---|---|
| Guard never tested with PPS **delta** semantics (unchanged values omitted) | C `test_delta_mode` (7 checks); Python `test_delta_mode_without_heartbeat_gives_false_stale`, `test_delta_mode_with_heartbeat_is_silent_and_still_catches_silence`, `test_touch_refreshes_rate_baseline`, `test_mock_publishes_deltas_like_pps` | **Yes, critical**: false STALE on steady sensors. Fixed (`guard_touch_object`). The "without heartbeat" test is the regression proof. |
| Gateway write policy (actuator-only, range check) had no C test; it lived inside the socket code | moved to `target/src/gateway_core.c`; C `test_gateway` (19 checks) | **Yes**: `"value": nan` and `1e999` passed the range check (NaN compares false) and an empty line was written to PPS with HTTP 200. Fixed with `isfinite()`. |
| Mock HTTP robustness | `test_mock_rejects_bad_writes`, `test_spec_api_matches_generated_table` | **Yes**: `NaN`/`Infinity` bodies (accepted by `json.loads`), a JSON array body or a bad `Content-Length` crashed the handler and dropped the connection. Fixed (400 responses). Verified: the new test fails on the previous `mock.py`. |
| PPS parser edge cases | C `test_ppsio_edges` (5 checks): `#@` marker, no trailing newline, empty read, a delta block with only `_seq`/`_ts`, empty attribute name | no |

## Known untested areas (honest list)
- QNX's own `pps` server: not available in SDP 8.0, so the clients were never run against it.
- Real hardware (x86 or Raspberry Pi): not tested; aarch64le builds only.
- Hardware-accelerated QEMU (WHPX/KVM): not used; all timing is from software emulation.
- vsbrokerd under hostile or malformed clients beyond the tested cases (huge writes, thousands of opens): not tested.
- Cockpit: checked by hand in one browser (Chromium-based).