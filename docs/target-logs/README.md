# Raw target logs

ssh output from one boot on 2026-12-11. It is unedited except for the notes in parentheses and, in 07, the HTTP
requests, which are summarised as `PS>` lines. Target: QNX 8.0.0 x86_64 image built with `mkqnximage` (4 vCPUs,
1 GB), in QEMU 11.1.93 with software emulation (TCG) on a Windows 11 laptop, started by
`target\scripts\qnx-qemu.cmd`. Binaries were built from this repository with QNX SDP 8.0 qcc and installed with
`make install`. Each `qnx#` line is the command that produced the output below it.

| file | what |
|---|---|
| `01_target_and_no_pps.txt` | `uname -a`, CPU count, and the stock image's missing `/pps` and `pps` |
| `02_03_broker_tests_and_soak.txt` | `test_broker_target` against `vsbrokerd` alone, then `vspps.sh start`, 120 s of driving, `vspps.sh status`, CPU use |
| `04_06_rt_demo_delta_faults.txt` | `rt_demo.sh`, a 3 s delta subscription to a steady object, the three injected faults and `slog2info -b vss_guard` |
| `07_gateway.txt` | HTTP checks from Windows through the QEMU port forward |
| `08_strict_mode.txt` | `vsbrokerd -s vss`: bad writes refused, the tyre-leak fault refused at the broker, the broker's rejection log |

Timing under TCG varies between runs. Compare phases within one log, not numbers across runs or with hardware.

QEMU's timer on Windows 11: Windows gives a process with no visible window the default 15.6 ms timer, so headless
QEMU ran the guest's 100 Hz feeder at only 64 Hz (128 ticks in 2 s in `rt_demo.sh`). `qnx-qemu.cmd` now starts
`qemu-timer.ps1`, which opts the QEMU process out of that throttling. These logs were taken with it: 200 ticks in
2 s.

The alert count in log 06 includes alerts raised while `rt_demo.sh` restarted the feeder: STALE alerts during the
restart gap. They are raised before each phase starts, so they are not counted in any phase. A restarted feeder
also starts its vehicle model from the initial state (for example the cabin at 31 °C), but `vss_guard` sees `_seq`
start again, treats it as a new publisher session and does not rate the jump; earlier logs showed a false RATE
alert here.
