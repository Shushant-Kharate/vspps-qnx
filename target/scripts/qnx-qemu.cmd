@echo off
rem Boot the mkqnximage QNX 8.0 x86_64 image in QEMU on Windows, headless, no admin rights needed.
rem   target\scripts\qnx-qemu.cmd [vm-dir]        default vm-dir: build\vm (made by mkqnximage)
rem Serial console goes to <vm-dir>\output\qemu.out. SSH: ssh -p 2222 root@127.0.0.1 (password root).
rem Gateway on the target (:8080) is forwarded to http://127.0.0.1:18080 on Windows (set GW_PORT to change;
rem 8080 is often taken on Windows, e.g. by Steam).
rem Software emulation (TCG); Windows Hypervisor Platform is not needed.
setlocal
set "HERE=%~dp0"
set "VM=%~1"
if "%VM%"=="" set "VM=%HERE%..\..\build\vm"
if not defined GW_PORT set "GW_PORT=18080"
if not defined QEMU_DIR set "QEMU_DIR=C:\Program Files\qemu"
rem The qemu-w64-setup-2026120x builds ship sdl2-compat without SDL3.dll; put a verified SDL3.dll
rem first on PATH (default build\sdl3, or set SDL3_DIR) or QEMU exits with "Failed loading SDL3 library".
if not defined SDL3_DIR set "SDL3_DIR=%HERE%..\..\build\sdl3"
set "PATH=%SDL3_DIR%;%QEMU_DIR%;%PATH%"
if not exist "%VM%\output\ifs.bin" (
  echo No image in "%VM%". Build one first, see tutorial step 4.
  exit /b 1
)
cd /d "%VM%"
del /q output\qemu.out output\qemu.pid 2>nul
rem Windows 11 gives a windowless process the 15.6 ms timer, which slows the guest's 100 Hz loop to
rem 64 Hz. qemu-timer.ps1 opts this QEMU process out of that throttling once it has started.
start "" /b powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%qemu-timer.ps1" -PidFile "%VM%\output\qemu.pid"
qemu-system-x86_64.exe -accel tcg,thread=multi -cpu max -smp 4 -m 1G ^
  -kernel output\ifs.bin -drive file=output\disk-qemu.vmdk,if=ide,id=drv0 ^
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:%GW_PORT%-:8080 ^
  -device virtio-net-pci,netdev=net0 -device virtio-rng-pci ^
  -display none -serial file:output\qemu.out -monitor none -pidfile output\qemu.pid
