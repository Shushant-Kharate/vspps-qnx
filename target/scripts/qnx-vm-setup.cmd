@echo off
rem Build a QNX 8.0 x86_64 QEMU image with mkqnximage, plus an SSH key and an ssh config for it.
rem Run from a cmd window after "call %USERPROFILE%\qnx800\qnxsdp-env.bat".
rem   target\scripts\qnx-vm-setup.cmd [vm-dir]        default: build\vm
rem Result: <vm-dir>\output\ifs.bin + disk-qemu.vmdk (boot with qnx-qemu.cmd)
rem         <vm-dir>\key\ssh_config  ->  ssh -F build\vm\key\ssh_config qnxvm
setlocal
set "HERE=%~dp0"
set "VM=%~1"
if "%VM%"=="" set "VM=%HERE%..\..\build\vm"
where mkqnximage >nul 2>nul || (echo mkqnximage not found: run "call %%USERPROFILE%%\qnx800\qnxsdp-env.bat" first & exit /b 1)
if not exist "%VM%\key" mkdir "%VM%\key"
for %%I in ("%VM%") do set "VM=%%~fI"
if not exist "%VM%\key\id_ed25519" ssh-keygen -q -t ed25519 -N "" -C vspps-qemu -f "%VM%\key\id_ed25519" || exit /b 1
rem The QNX sshd offers aes*-ctr only, and Windows OpenSSH's default MAC over QEMU's user network
rem fails with "Corrupted MAC on input", hence the explicit Ciphers/MACs.
(
  echo Host qnxvm
  echo   HostName 127.0.0.1
  echo   Port 2222
  echo   User root
  echo   IdentityFile "%VM%\key\id_ed25519"
  echo   UserKnownHostsFile "%VM%\key\known_hosts"
  echo   StrictHostKeyChecking accept-new
  echo   Ciphers aes128-ctr
  echo   MACs hmac-sha2-256
) > "%VM%\key\ssh_config"
set "PUB=%VM%\key\id_ed25519.pub"
set "PUB=%PUB:\=/%"
cd /d "%VM%"
mkqnximage --type=qemu --arch=x86_64 --noprompt --force --ip=dhcp --hostname=vspps --cpu=4 --data-size=256 "--ssh-ident=%PUB%"
