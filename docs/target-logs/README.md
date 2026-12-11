# Raw target logs

Unedited ssh output from one session on 2026-12-11. Target: QNX 8.0.0 x86_64 image built with `mkqnximage`
(4 vCPUs, 1 GB), QEMU 11.1.93 with software emulation (TCG) on a Windows 11 laptop with the host otherwise idle.
Binaries built from this repository with QNX SDP 8.0 qcc and installed with `make install`. Each `qnx#` line is
the command that produced the output below it.

| file | what |
|---|---|
| `01_target_and_no_pps.txt` | `uname -a`, CPU count, and the stock image's missing `/pps` and `pps` |
| `02_03_broker_tests_and_soak.txt` | `test_broker_target` against `vsbrokerd` alone, then `vspps.sh start`, 120 s of driving, `vspps.sh status`, CPU use |
| `04_06_rt_demo_delta_faults.txt` | `rt_demo.sh`, a 3 s delta subscription to a steady object, the three injected faults and `slog2info -b vss_guard` |
| `07_gateway.txt` | HTTP checks from Windows through the QEMU port forward |

Timing under TCG varies from run to run and with host load. An earlier session on the same day measured a wake-up
p50 of 141 us and a soak jitter p99 of 1.65 ms, against 382 us and 3.08 ms in these logs. Compare phases within
one log, not numbers across runs or with hardware.

The alert count in log 06 includes STALE alerts raised while `rt_demo.sh` restarted the feeder. Those are counted
before each phase starts, as the script's header explains, so they do not appear in any phase result.
