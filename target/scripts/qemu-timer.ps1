# Let a headless QEMU keep a 1 ms timer on Windows 11.
#
# Windows 11 ignores the timer-resolution request of a process with no visible window, so headless
# QEMU falls back to the default 15.6 ms timer. The guest's 100 Hz feeder then gets only 64 ticks a
# second (measured: 128 ticks in 2 s instead of 200). This script waits for QEMU's pid file and opts
# that one process out of the throttling (SetProcessInformation, ProcessPowerThrottling,
# PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION). No admin rights; it ends when QEMU ends.
# Started by qnx-qemu.cmd.
param([Parameter(Mandatory = $true)][string]$PidFile)

$src = @'
using System;
using System.Runtime.InteropServices;
public static class QemuTimer {
    [StructLayout(LayoutKind.Sequential)]
    public struct Throttling { public uint Version; public uint ControlMask; public uint StateMask; }
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetProcessInformation(IntPtr h, int cls, ref Throttling info, int size);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    public static int Apply(int pid) {
        IntPtr h = OpenProcess(0x0200, false, pid);          // PROCESS_SET_INFORMATION
        if (h == IntPtr.Zero) return Marshal.GetLastWin32Error();
        Throttling t = new Throttling();
        t.Version = 1;
        t.ControlMask = 0x4;                                   // IGNORE_TIMER_RESOLUTION: we decide it
        t.StateMask = 0;                                       // and the answer is: do not ignore it
        bool ok = SetProcessInformation(h, 4, ref t, Marshal.SizeOf(typeof(Throttling)));  // ProcessPowerThrottling
        int err = ok ? 0 : Marshal.GetLastWin32Error();
        CloseHandle(h);
        return err;
    }
}
'@
Add-Type -TypeDefinition $src

for ($i = 0; $i -lt 60; $i++) {
    if (Test-Path $PidFile) {
        $qemuPid = [int]((Get-Content $PidFile -Raw).Trim())
        if (Get-Process -Id $qemuPid -ErrorAction SilentlyContinue) {
            $err = [QemuTimer]::Apply($qemuPid)
            if ($err -eq 0) { Write-Output "qemu-timer: 1 ms timer kept for QEMU (pid $qemuPid)" }
            else { Write-Output "qemu-timer: could not set timer policy (error $err); guest timing follows the 15.6 ms Windows timer" }
            exit 0
        }
    }
    Start-Sleep -Milliseconds 500
}
Write-Output "qemu-timer: no QEMU pid file after 30 s ($PidFile)"
exit 1
