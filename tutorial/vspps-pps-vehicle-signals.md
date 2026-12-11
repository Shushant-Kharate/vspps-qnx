author: Shushant Kharate
summary: From a Windows PC to a validated vehicle signal bus on QNX 8.0 in QEMU, with a PPS-compatible broker you build yourself as a QNX resource manager, COVESA VSS names, pulse timers and real-time priorities.
id: pps-vehicle-signal-bus
categories: qnx,automotive,pps,qemu,resource-manager
environments: Web
status: Draft
feedback link: https://github.com/Shushant-Kharate/vspps-qnx/issues
analytics account: 

# Build a vehicle signal bus on QNX 8.0 (Windows + QEMU, no admin rights for the VM)

## Overview
Duration: 3

QNX 8.0 has no `/pps`. In this codelab you build a broker that brings it back and run a simulated EV on it.

In a car, the battery manager publishes the state of charge, the HVAC app reads the cabin temperature and the cluster shows the speed. Vehicle software is converging on COVESA Vehicle Signal Specification (VSS) names for these signals, such as `Vehicle.Powertrain.TractionBattery.StateOfCharge.Current`. QNX had a bus for them, PPS (Persistent Publish/Subscribe), where every signal is a file: changes are pushed to subscribers, and any process, even `cat` and `echo`, can take part with `open()`, `read()` and `write()`. QNX SDP 8.0 from QNX Everywhere installs no `pps` server. You will run `vsbrokerd`, a small PPS-compatible broker written as a QNX resource manager (about 800 lines of C, about 300 of them portable and unit-tested on Windows). The programs in this codelab and the shell work against it unchanged.

You start on a Windows 11 PC and end with a running, checked vehicle signal bus on a QNX 8.0 virtual machine. Everything runs natively on Windows: no WSL, no Linux VM, no admin rights for the QNX VM itself.

### What you'll build
![architecture](img/architecture.svg)

1. A QNX 8.0 x86_64 image with `mkqnximage`, booted headless in QEMU for Windows.
2. A PPS publisher in C, woken by a QNX pulse timer, and a subscriber that watches a whole directory with `.all?wait,delta`.
3. The full VSPPS stack: a simulated EV publishing 23 VSS signals, a separate guard process that catches out-of-range values, impossible jumps and silent sensors, and a browser cockpit.
4. A real-time experiment: saturate every CPU and watch which processes keep their timing.
5. A look inside the broker: how a resource manager keeps a reader blocked until a writer publishes.

### What you'll learn
- PPS object format (`name:encoding:value`) and open options (`?wait`, `?delta`, `.all`, `?nopersist`)
- A trap of delta mode that will bite every PPS subscriber you write, and the fix
- How to drive a periodic loop with `timer_create(SIGEV_PULSE)` + `MsgReceivePulse()`
- How a QNX resource manager answers `open()`/`read()`/`write()`/`poll()`, and why priority inheritance matters for a broker
- Why priorities, not CPU speed, protect a shared bus

### What you'll need
- Windows 11 (or Windows 10 22H2), 8 GB RAM, 10 GB free disk
- A free QNX Everywhere non-commercial licence (you create a myQNX account in step 2)
- Python 3.11 or newer, Git for Windows
- About 100 minutes the first time, a third of it for the SDP download and install

Positive
: No QNX yet? You can preview the stack on Windows in mock mode (step 15) and come back. Mock mode is a Python simulation, not QNX, and the cockpit says so.

### How to read this codelab
Commands are shown in boxes with a prompt that tells you where to type them:

| prompt | where |
|---|---|
| `PS>` | Windows PowerShell, in the `vspps` folder |
| `cmd>` | a Command Prompt (`cmd.exe`) in the `vspps` folder, with the QNX environment loaded (step 2) |
| `qnx#` | the QNX 8.0 shell, reached with `ssh` (step 5) |

Each step ends with an expected output block. The outputs shown were recorded on a Windows 11 laptop on 2026-12-11. If yours differs, look at Troubleshooting (step 16) before moving on.

## Install QNX SDP 8.0 on Windows
Duration: 15

1. In a browser, open **https://qnx.software/en/developers/get-started/qnx-everywhere**, create a myQNX account and request the free non-commercial licence. Read and accept the licence terms yourself.
2. Download and install the QNX Software Center for Windows. Start it, sign in, add your licence, and install QNX SDP 8.0 into the default `C:\Users\<you>\qnx800`.
3. Get the code:
```
PS> cd $HOME\Desktop
PS> git clone https://github.com/Shushant-Kharate/vspps-qnx.git vspps
PS> cd vspps
```
4. Open a Command Prompt in the same folder and load the QNX environment. You need this in every new `cmd` window:
```
cmd> call %USERPROFILE%\qnx800\qnxsdp-env.bat
cmd> qcc -V
```
Expected output (real output from a QNX SDP 8.0 install):
```
cc: targets available in C:/Users/<you>/qnx800/host/win64/x86_64/etc/qcc:
	12.2.0,gcc_ntoaarch64le
	...
	12.2.0,gcc_ntox86_64	(default)
	12.2.0,gcc_ntox86_64_cxx
	12.2.0,gcc_ntox86_64_gpp
```
The SDP for Windows brings its own `make`, `sh` and `mkqnximage`, so everything below runs from this `cmd` window.

## Install QEMU for Windows
Duration: 5

1. Open **https://www.qemu.org/download/#windows** and follow the link to the 64-bit Windows installers (`qemu.weilnetz.de/w64/`). Download the newest `qemu-w64-setup-<date>.exe` and its `.sha512` file.
2. Check the download before you run it:
```
PS> (Get-FileHash -Algorithm SHA512 $HOME\Downloads\qemu-w64-setup-<date>.exe).Hash.ToLower()
PS> Get-Content $HOME\Downloads\qemu-w64-setup-<date>.sha512
```
The two hashes must be identical.
3. Run the installer. Windows asks once for administrator approval (this is the only admin prompt in the codelab). Keep the default folder `C:\Program Files\qemu`.
4. Check it:
```
PS> & "C:\Program Files\qemu\qemu-system-x86_64.exe" --version
```
Expected output:
```
QEMU emulator version 11.1.93 (v11.2.0-rc3-12135-g148a6f05c2)
```

Negative
: **"Failed loading SDL3 library" and nothing else?** Some December 2026 builds ship `SDL2.dll` as *sdl2-compat*, which needs an `SDL3.dll` the installer does not include. Download the official Windows x64 release zip of SDL3 from github.com/libsdl-org/SDL/releases, and copy its `SDL3.dll` to `vspps\build\sdl3\`. The boot script in step 5 puts that folder first on `PATH`. We run QEMU without a window, but the DLL still has to load.

## Build a QNX 8.0 target image
Duration: 5

`mkqnximage` (part of the SDP) builds a bootable QNX image from the SDP's own binaries, no extra download. The helper script also makes an SSH key, so you never type a password into the VM:
```
cmd> target\scripts\qnx-vm-setup.cmd
```
Expected output (last lines):
```
Building disk . . .
Target type: qemu
Architecture: x86_64
...
--cpu='4'
--data-size='256'
```
What the script did:
- `build\vm\output\ifs.bin` (the boot image, about 11 MB) and `disk-qemu.vmdk` (system and `/data` partitions).
- `build\vm\key\id_ed25519`, a new SSH key; its public half is installed in the image for `root`.
- `build\vm\key\ssh_config`, so `ssh -F build\vm\key\ssh_config qnxvm` reaches the VM.

## Boot the target and log in
Duration: 5

```
cmd> start "" /b target\scripts\qnx-qemu.cmd
```
QEMU runs in the background with no window. It uses QEMU's user-mode network and forwards two ports to your PC, which is why no admin rights or network bridge are needed:

| on Windows | in the VM |
|---|---|
| `127.0.0.1:2222` | `sshd` on port 22 |
| `127.0.0.1:18080` | the VSPPS cockpit on port 8080 (8080 on Windows is often taken, for example by Steam) |

The serial console is written to `build\vm\output\qemu.out`. After about 40 seconds:
```
PS> Get-Content build\vm\output\qemu.out -Tail 3
```
Expected output:
```
Process count:22
Startup complete
QNX vspps 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
```
Now log in:
```
PS> ssh -F build\vm\key\ssh_config qnxvm
qnx# uname -a
QNX vspps 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
qnx# ls /pps
ls: /pps: No such file or directory
```
There is no `/pps` and no `pps` binary on this image. That is what the next step fixes.

Positive
: QEMU here uses software emulation (TCG), so it works on any PC, with or without Hyper-V settings. It is slower than real hardware, and its timing depends on how busy your PC is. Read every number in this codelab as a comparison between phases, never as a QNX benchmark.

## Build the broker and explore PPS from the shell
Duration: 8

Build all target programs, including the broker `vsbrokerd`, and copy them to `/data/vspps` on the VM:
```
cmd> cd target
cmd> make
cmd> make install TARGET=qnxvm SSH_OPTS="-F ../build/vm/key/ssh_config"
cmd> cd ..
```
Expected output of `make` (paths shortened):
```
mkdir -p build/x86_64
qcc -O2 -g -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra ... -o build/x86_64/vsbrokerd src/vsbrokerd.c src/broker_core.c
qcc ... -o build/x86_64/vss_feeder src/vss_feeder.c ... -lm
qcc ... -o build/x86_64/vss_guard src/vss_guard.c ... -lslog2 -lm
qcc ... -o build/x86_64/vss_gateway src/vss_gateway.c src/gateway_core.c ... -lsocket -lm
qcc ... -o build/x86_64/cpu_hog src/cpu_hog.c
```
No warnings. Start the broker on the VM; it takes over the path `/pps`:
```
qnx# /data/vspps/vsbrokerd &
vsbrokerd: serving PPS-compatible objects at /pps
```
Publish a value with `echo` and read it back with `cat`:
```
qnx# mkdir /pps/vss
qnx# echo "Speed:n:42.5" >> /pps/vss/Vehicle
qnx# cat /pps/vss/Vehicle
```
Expected output:
```
@Vehicle
Speed:n:42.5
```
The first write created the object `Vehicle`. Each attribute line is `name:encoding:value`. Empty encoding is a string, `n` a number, `b` a boolean.

Open a second PowerShell window, log in again and subscribe. `wait` makes `read()` block until something changes; `delta` returns only what changed:
```
qnx# cat "/pps/vss/Vehicle?wait,delta"
@Vehicle
Speed:n:42.5
```
The first delta read is the current state. Back in the first window, `echo "Speed:n:50" >> /pps/vss/Vehicle`. The subscriber prints at once:
```
@Vehicle
Speed:n:50
```
Write `Speed:n:50` again: nothing appears, because the value did not change. Press `Ctrl+C` to stop the subscriber. No client code was needed: `echo` and `cat` are enough.

Positive
: Have QNX's own `pps` server? If your image has it, you can start `pps` instead of `vsbrokerd`. The later steps should work the same, but this is untested. `vspps.sh` picks whichever is available, and `VSPPS_BROKER=pps` or `VSPPS_BROKER=vsbrokerd` forces one.

## Map VSS onto PPS and generate the signal table
Duration: 5

On Windows:
```
PS> cd host
PS> python -m vspps lint
```
Expected output:
```
23 signals in 17 PPS objects; 0 error(s), 0 warning(s)
```
VSPPS uses one rule to map the VSS tree onto PPS: the branch becomes the object, the leaf becomes the attribute.

| VSS leaf | PPS object | attribute |
|---|---|---|
| `Vehicle.Speed` | `/pps/vss/Vehicle` | `Speed` |
| `Vehicle.Powertrain.TractionBattery.StateOfCharge.Current` | `/pps/vss/Vehicle.Powertrain.TractionBattery.StateOfCharge` | `Current` |
| `Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature` | `/pps/vss/Vehicle.Cabin.HVAC.Station.Row1.Driver` | `Temperature` |

All objects sit directly in `/pps/vss` (a flat layout), so one subscription to the special `.all` object sees the whole bus, and the signals of one branch arrive together in one block.

Generate the C table that every target program shares:
```
PS> python -m vspps gen
PS> cd ..
```
Expected output:
```
wrote ...\target\generated\vss_signals.h
wrote ...\target\generated\vss_signals.c
wrote ...\target\generated\PPS_LAYOUT.md
```
Open `target/generated/PPS_LAYOUT.md`: each signal has its range, publish rate and maximum rate of change, taken from the spec. `vss_guard` checks every update against them and raises an alert.

## Publish with a pulse-driven timer
Duration: 8

A real-time publisher should not `sleep()` in a loop: every wake-up is late by a bit and the period drifts. On QNX the usual pattern is a timer that delivers a pulse to a channel the thread blocks on. Open `tutorial/code/pps_pub.c`; the core is:
```c
int chid = ChannelCreate(_NTO_CHF_PRIVATE);                 /* channel only this process may use */
int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, TICK_CODE, 0);
timer_create(CLOCK_MONOTONIC, &ev, &tid);                   /* expiry = a pulse on our channel */
...
MsgReceivePulse(chid, &p, sizeof(p), NULL);                 /* block until the next tick */
write(fd, "Speed:n:48.2\n", ...);                            /* publish */
```
Positive
: `_NTO_CHF_PRIVATE` matters on QNX 8.0: a channel *without* it is public, and creating a public channel needs the `PROCMGR_AID_PUBLIC_CHANNEL` ability. A private channel is the right choice for a process's own timer.

Build on Windows, copy, run on the target:
```
cmd> qcc -Vgcc_ntox86_64 -o build\pps_pub tutorial\code\pps_pub.c
cmd> scp -F build\vm\key\ssh_config build\pps_pub qnxvm:/data/
qnx# /data/pps_pub &
qnx# cat "/pps/vss/Vehicle?wait,delta"
```
Expected output: a new block every 20 ms, with the speed ramping by 0.2:
```
@Vehicle
Speed:n:0.2
@Vehicle
Speed:n:0.4
...
```
Press `Ctrl+C`, and leave `pps_pub` running for the next step.

## Subscribe to the whole bus
Duration: 5

`tutorial/code/pps_sub.c` opens one file:
```c
int fd = open("/pps/vss/.all?wait,delta", O_RDONLY);
```
- `.all` merges every object in the directory; each block starts with `@ObjectName`.
- In delta mode one `read()` can return changes from several objects, so the code loops over lines.

```
cmd> qcc -Vgcc_ntox86_64 -o build\pps_sub tutorial\code\pps_sub.c
cmd> scp -F build\vm\key\ssh_config build\pps_sub qnxvm:/data/
qnx# /data/pps_sub
```
Expected output:
```
Vehicle.Speed = 10.2 (encoding 'n')
Vehicle.Speed = 10.4 (encoding 'n')
```
From the other window, inject a bad value: `qnx# echo "Speed:n:400" >> /pps/vss/Vehicle`. The subscriber prints:
```
Vehicle.Speed = 400 (encoding 'n')
  ALERT: Vehicle.Speed above 250 km/h
```
That `if` is the seed of a guard. Stop both programs and the hand-started broker before the next step (the broker keeps everything in RAM, so this also clears the test objects):
```
qnx# slay pps_pub pps_sub vsbrokerd
```

## The delta-mode trap: a silent sensor or a steady one?
Duration: 5

A guard must also catch a sensor that stops publishing (a crashed ECU sends nothing). The obvious design: remember when each attribute last arrived and alarm when it is too old. Try it in your head against delta mode:

1. A tyre pressure is 241 kPa and stays 241 kPa.
2. The publisher writes `FrontRightPressure:n:241` every second.
3. Delta mode reports changes. You saw it in step 6: writing the same value again printed nothing. The steady pressure never shows up again, and the naive guard calls a perfectly healthy tyre sensor "stale".

See it yourself once the full stack runs (step 11):
```
qnx# cat "/pps/vss/Vehicle.Chassis.Tires?wait,delta"
```
Expected output (recorded, stopped after 3 seconds):
```n@Vehicle.Chassis.Tires
FrontLeftPressure:n:240
FrontRightPressure:n:241
RearLeftPressure:n:236
RearRightPressure:n:237
_seq:n:1943
_ts:n:276617510645
@Vehicle.Chassis.Tires
_seq:n:2221
_ts:n:277616988583
@Vehicle.Chassis.Tires
_seq:n:2499
_ts:n:278616760924
```nOnly the first block has the pressures. Every later block carries just `_seq` (a counter) and `_ts` (a CLOCK_MONOTONIC timestamp), which the feeder changes on every write.

The fix used by `vss_guard`: a block that carries the publisher's `_ts` proves the publisher is alive, so it refreshes every signal of that object (`guard_touch_object()` in `target/src/guard_core.c`). A steady value stays fresh; a silent object still goes stale, because no block arrives at all.

Positive
: The repository has a regression test for this: `run_delta()` in `target/tests/test_core.c` replays a 240-second drive in delta mode. Without the heartbeat it raises false STALE alerts; with it, zero. Run it on Windows with `python tools/check_c.py`.

## Run the full stack: broker, feeder, guard and gateway
Duration: 8

```
qnx# cd /data/vspps && ./vspps.sh start
```
Expected output (object list shortened):
```
starting vsbrokerd (PPS-compatible broker) at /pps
VSPPS running. Cockpit: http://<target-ip>:8080/   logs: /data/vspps/log/vss_*.log
Objects:
VSPPS.Alerts
VSPPS.Control
VSPPS.Feeder
VSPPS.Latency
Vehicle
Vehicle.ADAS.ABS
...
```
What runs now:
- `vsbrokerd`, the broker, serving `/pps`.
- `vss_feeder` at `SCHED_FIFO` 40: a 100 Hz pulse-timer loop publishing 23 signals, each object at the rate the spec declares. Sensor objects are opened with `?nopersist`, because last boot's speed must never be read as current.
- `vss_guard`: supervisor at priority 45 (checks staleness 20 times a second), reader at 44 (validates every update from `.all?wait,delta`).
- `vss_gateway` at the default priority: HTTP and Server-Sent Events on port 8080.

Check the health of the bus:
```
qnx# ./vspps.sh status
```
Expected output (real, numbers differ on your PC):
```
 1273878   1 data/vspps/vsbrokerd          40r RECEIVE        1
 1294359   1 data/vspps/vss_feeder         40f RECEIVE        1
 1306648   1 data/vspps/vss_guard          45f RECEIVE        1
 1306648   2 data/vspps/vss_guard          44f REPLY          1273878
 ...
--- /pps/vss/VSPPS.Feeder
@VSPPS.Feeder
period_us:n:10000
priority:n:40
ticks:n:499
jitter_p99_us:n:1663
jitter_p50_us:n:498
overruns:n:0
...
--- /pps/vss/VSPPS.Alerts
@VSPPS.Alerts
```
Look at the `pidin` lines: the guard's reader thread (44) is `REPLY`-blocked on vsbrokerd. That is a blocked `read()` of `.all?wait,delta`. vsbrokerd shows priority 40, although nobody started it at 40: it inherited the priority of the feeder whose `write()` it was serving (step 14 explains why). `VSPPS.Alerts` has no `count`: no alerts. Wait two minutes and run `status` again: a healthy drive must still show none.

Now break the car on purpose. The feeder subscribes to `VSPPS.Control`:
```
qnx# echo "fault::tire_leak" >> /pps/vss/VSPPS.Control
qnx# sleep 20; cat /pps/vss/VSPPS.Alerts
```
Expected output (real, numbers differ):
```
@VSPPS.Alerts
count:n:2
last::140 kPa below min 150
last_path::Vehicle.Chassis.Tires.FrontLeftPressure
last_kind::RANGE
```
Try `fault::speed_spike` (expect `RATE` on `Vehicle.Speed`) and `fault::stale_steering` (expect `STALE` on `Vehicle.Chassis.SteeringWheel.Angle` within a second), then `fault::none`. The same alerts are in the QNX system log:
```
qnx# slog2info -b vss_guard
Dec 11 09:06:49.408  vss_guard.3395609  alerts  0  RATE Vehicle.Speed: changed 3910 km/h/s, limit 40
Dec 11 09:06:54.559  vss_guard.3395609  alerts  0  STALE Vehicle.Chassis.SteeringWheel.Angle: no update for 294 ms (limit 250 ms)
```

## Watch priorities protect the bus
Duration: 6

```
qnx# ./rt_demo.sh
```
It takes about 45 seconds. Real output from the 4-CPU VM of this codelab:
```
== phase 1: idle system, feeder SCHED_FIFO 40
feeder: 200 ticks in 2 s; priority:n:40 jitter_p99_us:n:2898 window_max_us:n:4720 overruns:n:0
p50_us:n:351 p99_us:n:724
alerts raised in this phase: 0
cpu_hog: 4 threads spinning at SCHED_RR prio 9 for 12 s
== phase 2: CPU hogs on every CPU at prio 9, feeder at 40 (expect: same jitter, 0 alerts)
feeder: 200 ticks in 2 s; priority:n:40 jitter_p99_us:n:2613 window_max_us:n:1560 overruns:n:0
p50_us:n:340 p99_us:n:703
alerts raised in this phase: 0
cpu_hog: 4 threads spinning at SCHED_RR prio 9 for 10 s
== phase 3: feeder demoted to prio 5, below the hogs (expect: feeder starves, STALE alerts from vss_guard)
feeder: no statistics update for 2 s (starved); its last published numbers are stale
p50_us:n:336 p99_us:n:710
alerts raised in this phase: 20   last: last::no update for 3002 ms (limit 3000 ms) last_kind::STALE
== restored feeder at priority 40
```
1. Idle: the feeder runs at `SCHED_FIFO` 40 and completes 100 ticks a second.
2. Every CPU loaded: `cpu_hog` starts one spinning thread per CPU at priority 9. The CPUs are 100% busy, yet the feeder still completes 100 ticks a second and no alert is raised. Your ssh session keeps working too: the shell and sshd run at the default priority 10, above the hogs. So does the broker, which runs at the priority of whoever it serves.
3. A priority mistake: the feeder is restarted at priority 5, below the hogs, and starves. It cannot even update its own statistics, which is what the `feeder:` line reports. The guard's supervisor at 45 still runs, so STALE alerts appear.

Each restart also resets the feeder's vehicle model, so the cabin temperature jumps back to 31 °C. The guard does not call that an impossible jump: the feeder numbers its writes with `_seq`, and when `_seq` starts again the guard treats it as a new publisher session (`guard_object_seq()` in `guard_core.c`) and logs `publisher of ... restarted`.

Negative
: These microseconds come from software emulation on a laptop. When the PC is busy with other programs, QEMU's timing gets worse in every phase. Compare the phases with each other, never with real hardware.

## View the cockpit from your Windows browser
Duration: 4

Open **http://127.0.0.1:18080/** (QEMU forwards it to port 8080 in the VM). The badge reads LIVE: QNX 8.0 target, and the counter shows the PPS events per second the gateway relays. Try:
- Move the HVAC slider. The gateway writes the actuator object, the feeder subscribes to it, and the cabin temperature follows over the next minute.
- Click Try to write Vehicle.Speed. The gateway refuses with `only actuators are writable`: only signals the spec marks as actuators can be written, and only inside their range.
- Click the fault buttons and watch the alerts panel.

## Inside the broker: a QNX resource manager
Duration: 10

Why did `cat`, `echo`, `ls` and your own programs talk to `/pps` without any library? Because on QNX a path can be owned by a resource manager, an ordinary process that receives the messages behind `open()`, `read()`, `write()`. Open `target/src/vsbrokerd.c`:

```c
dispatch_t *dpp = dispatch_create();
iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
cf.open = io_open;  cf.mknod = io_mknod;  cf.unlink = io_unlink;     /* path-level messages */
iof.read = io_read; iof.write = io_write; iof.notify = io_notify;     /* per-open messages */
iof.unblock = io_unblock; iof.close_ocb = io_close;
resmgr_attach(dpp, &ra, "/pps", _FTYPE_ANY, _RESMGR_FLAG_DIR, &cf, &iof, &g_dir_attr);
```
`_RESMGR_FLAG_DIR` gives vsbrokerd everything *under* `/pps`; `io_open` receives the rest of the path (`vss/.all?wait,delta`) and parses the options itself.

`?wait` works because `io_read` can leave a reader without a reply:
```c
c->blocked = ctp->rcvid;          /* remember who is waiting */
return _RESMGR_NOREPLY;           /* the client stays REPLY-blocked; no thread, no polling */
```
Later, `io_write` applies the change and calls `wake_subscribers()`, which renders the delta for each waiting reader and answers it with `MsgReply(c->blocked, ...)`. That is the `REPLY` state you saw in `pidin`. `poll()`/`select()` work the same way via `iofunc_notify()` and `iofunc_notify_trigger()`, and a signal to a blocked reader arrives as `io_unblock`, which answers it with `EINTR`.

Priority inheritance: QNX message passing runs the server at the priority of the client it is serving. When the feeder at 40 writes, vsbrokerd works at 40; when your shell at 10 writes, it works at 10. So a low-priority writer delays a high-priority one by at most one short message, even though the broker has one thread. That is why vsbrokerd showed `40r` in `pidin`.

Everything that is not QNX-specific (object store, PPS text parsing, per-subscriber change tracking) lives in `target/src/broker_core.c` and is unit-tested on Windows by `python tools/check_c.py`. On the target, a separate test checks the behaviour through ordinary POSIX calls and measures how fast a write wakes a blocked reader:
```
cmd> qcc -Vgcc_ntox86_64 -o build\test_broker_target target\tests\test_broker_target.c
cmd> scp -F build\vm\key\ssh_config build\test_broker_target qnxvm:/data/
qnx# /data/test_broker_target
wake latency over 1000 samples: p50 373.1 us, p99 521.9 us, max 939.0 us
36 passed, 0 failed
```
(It needs a broker at `/pps`: run it while the stack is up.)

### Strict mode: refuse bad data at the broker
The guard reports a bad value after subscribers have read it. A resource manager can do better: it sees every `write()` before anyone else. Start the stack with the broker in strict mode:
```nqnx# ./vspps.sh stop-all; sleep 1; VSPPS_STRICT=1 ./vspps.sh start
qnx# echo "Speed:n:400" >> /pps/vss/Vehicle || echo refused
refused
qnx# echo "Sped:n:40" >> /pps/vss/Vehicle || echo refused
refused
qnx# cat log/vsbrokerd.log
vsbrokerd: serving PPS-compatible objects at /pps
vsbrokerd: strict mode: writes to /pps/vss/ must follow the VSS spec
vsbrokerd: rejected write #1 to vss/Vehicle: Vehicle.Speed: 400 km/h outside 0..250
vsbrokerd: rejected write #2 to vss/Vehicle: Vehicle.Sped is not in the VSS spec
```n`vsbrokerd -s vss` installs a check on `broker_core`'s write path (`b->check`). For each line it looks the attribute up in the same generated table the guard uses (`vss_policy.c`): unknown attribute, wrong type or a value outside the range, and `io_write` returns `EINVAL`. Nothing is applied and no subscriber is woken. Now try `echo fault::tire_leak >> /pps/vss/VSPPS.Control`: the broker refuses every tyre write below 150 kPa, so the stored pressure never drops below it, and after 3 s the guard reports the tyres STALE, because their publisher is no longer getting through. Rate of change and staleness need history, so they stay with the guard. `./vspps.sh stop-all; sleep 1; ./vspps.sh start` returns to the default mode.

Negative
: vsbrokerd implements the part of PPS that VSPPS and typical clients use. It keeps objects in RAM only (no persistence across reboots) and has no `?f=` filters, server objects or backlog purge notices. It is a teaching and demo broker, not a certified replacement for QNX PPS. Every object is world-writable (0666): any local process can publish any signal or inject a fault.

## No QNX yet? Preview in mock mode
Duration: 3

Everything except the QNX target runs on Windows with Python 3.11:
```
PS> cd host
PS> python -m vspps mock
```
Open http://127.0.0.1:8080/ (or the port it prints). The badge reads MOCK MODE: a Python simulation of the feeder, PPS (including delta mode) and the guard. Timing tiles in mock mode measure the Python mock, not QNX; ignore them.

## Troubleshooting
Duration: 4

| symptom | cause and fix |
|---|---|
| `qcc`, `make` or `mkqnximage` not found | run `call %USERPROFILE%\qnx800\qnxsdp-env.bat` in this `cmd` window |
| `qcc` licence error | open the QNX Software Center and check the licence is deployed on this PC |
| QEMU shows "Failed loading SDL3 library" and exits | put the official `SDL3.dll` in `build\sdl3\` (step 3 note) or set `SDL3_DIR` |
| `Could not set up host forwarding rule 'tcp:127.0.0.1:18080-:8080'` | another program uses that port: `set GW_PORT=18081` before `qnx-qemu.cmd`, then browse to that port |
| `ssh: connect to host 127.0.0.1 port 2222: Connection refused` | the VM is still booting (wait for `Startup complete` in `qemu.out`) or QEMU is not running (`tasklist | findstr qemu`) |
| `Corrupted MAC on input` | use the generated `ssh_config` (it sets `Ciphers aes128-ctr` and `MACs hmac-sha2-256`) |
| `Permissions for '...id_ed25519' are too open` | the key must be readable only by you; keep it under your user profile, not on a shared drive |
| `ls: /pps: No such file or directory` | start the broker: `./vspps.sh start`, or `/data/vspps/vsbrokerd &` |
| `vsbrokerd: /pps already exists` | a broker (vsbrokerd or pps) is already running; that is fine, use it |
| `scp: dest open ...: Failure` during `make install` | a program you are replacing is running: `qnx# /data/vspps/vspps.sh stop-all`, then retry |
| `open /pps/vss/...: No such file or directory` | the broker restarted and lost its RAM objects: `./vspps.sh stop-all` and `./vspps.sh start` |
| `cannot find -lslog2` | `make VSPPS_NO_SLOG2=1` (alerts still go to PPS and stdout) |
| `pthread_setschedparam(SCHED_FIFO, ...)` fails | run as `root` |
| alerts appear while the car is healthy | send `cat /pps/vss/VSPPS.Alerts` and `/data/vspps/log/vss_guard.log` with an issue; this is a bug |
| `rt_demo.sh` shows about 128 ticks in 2 s instead of 200 | QEMU is on the 15.6 ms Windows timer. Start it with `qnx-qemu.cmd`, which runs `qemu-timer.ps1`; if PowerShell scripts are blocked, run `powershell -ExecutionPolicy Bypass -File target\scripts\qemu-timer.ps1 -PidFile build\vm\output\qemu.pid` |
| jitter of several milliseconds in every phase | your PC is busy; QEMU's software emulation slows down with it. Close other heavy programs and rerun |
| phase 3 shows no STALE alerts | check `cpu_hog` printed one thread per CPU (`pidin info` shows the CPU count); override with `HOG_THREADS=<n> ./rt_demo.sh` |

## Clean up
Duration: 1
```
qnx# /data/vspps/vspps.sh stop-all
qnx# shutdown
```
If QEMU is still running afterwards, stop it from Windows: `PS> Stop-Process -Name qemu-system-x86_64`. Delete `build\vm` to remove the image and its SSH key.

## Congratulations
Duration: 1

You built a PPS-compatible broker, ran a VSS feeder and guard on it, and watched the guard catch a starved publisher.

### Next steps
- Replace the simulated feeder with a CAN or SOME/IP source.
- Restrict who may write actuator objects with file permissions in `io_open` or a QNX security policy.
- Generate the table from the full COVESA VSS release with `vss-tools`, then run `vspps lint` on it.
- Compare with QNX's open-source QPP (QNX POSIX PubSub), which generates its signal files from a VSS catalog.

### Reference
- QNX 8.0 *Writing a Resource Manager* and C Library Reference: `resmgr_attach()`, `iofunc_notify()`, `MsgReply()`, `ChannelCreate()`, `timer_create()`, `MsgReceivePulse()`, `slog2f()`
- QNX PPS Developer's Guide (QNX 7.1 documentation) for the object format and options vsbrokerd follows
