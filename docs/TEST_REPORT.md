# Test report

Run on 2026-12-11. Host: Windows 11, Python 3.11.9, pytest 9.2.0, zig 0.17.1 (its bundled clang via `pip install ziglang`), QNX SDP 8.0 qcc.
Target: QNX 8.0 x86_64 image from `mkqnximage`, 4 vCPUs, QEMU 11.1.93 with software emulation (TCG) on the same laptop. Everything in the on-target section below ran on QNX 8.0, on our broker `vsbrokerd` (SDP 8.0 from QNX Everywhere installs no `pps`). Raw ssh output: [`target-logs/`](target-logs/).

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
| `python -m pytest host/tests -v` | 33 passed |
| `python tools/check_c.py`, C unit tests (`target/tests/test_core.c`, native Windows build) | 138 passed, 0 failed |
| `python tools/check_c.py`, compile of `broker_core.c`, `vss_policy.c`, `vss_feeder`, `vss_guard`, `vss_gateway`, `cpu_hog`, `tutorial/code/pps_sub.c` for x86_64-linux-musl with `-Wall -Wextra -Werror` (POSIX `rt_posix.c`) | OK |
| `python tools/check_c.py`, type-check of `rt_qnx.c`, `vss_guard.c` with slog2, `tutorial/code/pps_pub.c` against `tools/qnx_stub` (QNX 8.0 prototypes) with `-Werror` | OK |
| `python -m vspps lint` | `23 signals in 17 PPS objects; 0 error(s), 0 warning(s)` |
| manual: cockpit in a browser against `python -m vspps mock --port 8765` | MOCK MODE badge, 285 PPS events/s, 0 alerts, steady 1 Hz signals show ages below 1 s (delta heartbeat works in the UI) |

## Real QNX SDP 8.0 build (2026-12-11, Windows 11, SDP at `%USERPROFILE%\qnx800`)
```
cmd> call %USERPROFILE%\qnx800\qnxsdp-env.bat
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
| `test_broker_target` (36 checks through POSIX calls) | 36 passed, 0 failed; wake latency of a blocked `.all?wait,delta` reader, 1000 samples: p50 373 us, p99 522 us, max 939 us ([log](target-logs/02_03_broker_tests_and_soak.txt)) |
| `./vspps.sh start` | starts vsbrokerd, feeder (40f), guard (45f supervisor, 44f reader), gateway (10r); unchanged client code |
| 2-minute soak, host idle | 12,195 ticks, 5 overruns, 0 alerts; jitter p50 520 us, p99 2914 us; guard latency p50 355 us, p99 907 us (33,619 samples); vsbrokerd 5076k ([log](target-logs/02_03_broker_tests_and_soak.txt)) |
| `rt_demo.sh` | phase 1: 200 ticks in 2 s, 0 alerts; phase 2 (4 hogs, prio 9): 200 ticks in 2 s, 0 overruns, 0 alerts; phase 3 (feeder prio 5): feeder silent, 20 STALE alerts; no RATE alert from the feeder restarts ([log](target-logs/04_06_rt_demo_delta_faults.txt)) |
| checklist 3: `cat "/pps/vss/Vehicle.Chassis.Tires?wait,delta"` | first block: all 4 pressures + `_seq`/`_ts`; later blocks only `_seq`/`_ts`, once a second |
| faults | `tire_leak` -> RANGE; `speed_spike` -> RATE; `stale_steering` -> STALE `no update for 254 ms (limit 250 ms)`; all in `slog2info -b vss_guard` ([log](target-logs/04_06_rt_demo_delta_faults.txt)) |
| gateway | `/api/snapshot` JSON; `/api/set` HVAC -> `{"ok":true}`; `Vehicle.Speed` -> `only actuators are writable`; cockpit LIVE badge in a browser ([log](target-logs/07_gateway.txt)) |
| strict mode, `VSPPS_STRICT=1 ./vspps.sh start` | out-of-range, non-numeric and unknown-attribute writes fail (exit status 1) and are logged by vsbrokerd; with `tire_leak` the stored pressure stays at or above 150 kPa and the guard reports the tyres STALE ([log](target-logs/08_strict_mode.txt)) |
| host under load (other programs ~70% CPU) | jitter p50 5.5 ms, p99 6.6 ms, 16 overruns: QEMU TCG timing follows host load |
| QEMU without `qemu-timer.ps1` | 128 ticks in 2 s instead of 200, soak jitter p50 5.6 ms: Windows 11 gave the windowless QEMU process the 15.6 ms timer. Fixed by opting QEMU out of timer throttling |

Bugs found on the target and fixed (both covered by `test_broker_target`):
- `ls /pps` printed nothing: QNX 8.0 `readdir()` sends `_IO_XTYPE_READDIR`, which `io_read` rejected. Now accepted.
- `grep` on an object found nothing, so `rt_demo.sh` counted 0 alerts in phase 3: toybox `grep` reads with `pread()` (`_IO_XTYPE_OFFSET`) and small buffers. Plain opens now have ordinary file semantics (offset, EOF, pread); `?delta`/`?wait` opens keep the rest of a rendering for the next small read. The new check fails against the old binary (35/36).

## Codelab walkthrough (2026-12-11)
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
| 15 mock mode | run |

## Gaps found and tests added
| gap | new tests | bug found? |
|---|---|---|
| Guard never tested with PPS delta semantics (unchanged values omitted) | C `test_delta_mode` (7 checks); Python `test_delta_mode_without_heartbeat_gives_false_stale`, `test_delta_mode_with_heartbeat_is_silent_and_still_catches_silence`, `test_touch_refreshes_rate_baseline`, `test_mock_publishes_deltas_like_pps` | Yes: false STALE on steady sensors. Fixed (`guard_touch_object`). The "without heartbeat" test is the regression proof. |
| Gateway write policy (actuator-only, range check) had no C test; it lived inside the socket code | moved to `target/src/gateway_core.c`; C `test_gateway` (19 checks) | Yes: `"value": nan` and `1e999` passed the range check (NaN compares false) and an empty line was written to PPS with HTTP 200. Fixed with `isfinite()`. |
| Mock HTTP robustness | `test_mock_rejects_bad_writes`, `test_spec_api_matches_generated_table` | Yes: `NaN`/`Infinity` bodies (accepted by `json.loads`), a JSON array body or a bad `Content-Length` crashed the handler and dropped the connection. Fixed (400 responses). Verified: the new test fails on the previous `mock.py`. |
| PPS parser edge cases | C `test_ppsio_edges` (5 checks): `#@` marker, no trailing newline, empty read, a delta block with only `_seq`/`_ts`, empty attribute name | no |

## Untested areas
- QNX's own `pps` server: not installed by SDP 8.0 from QNX Everywhere, so the clients were never run against it.
- Real hardware (x86 or Raspberry Pi): not tested; aarch64le builds only.
- Hardware-accelerated QEMU (WHPX/KVM): not used; all timing is from software emulation.
- vsbrokerd under hostile or malformed clients beyond the tested cases (huge writes, thousands of opens): not tested.
- Cockpit: checked by hand in one browser (Chromium-based).