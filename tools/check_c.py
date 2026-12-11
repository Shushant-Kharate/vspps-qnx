"""Off-target checks for the C code, using zig's bundled clang (pip install ziglang).

1. builds and runs target/tests/test_core.c natively on the host (portable code: ppsio, guard, model)
2. compiles every target program with -Wall -Wextra -Werror for x86_64-linux-musl against the
   POSIX fallback (rt_posix.c) to type-check QNX-only code without the SDP

3. type-checks the QNX-only code (rt_qnx.c, slog2 in vss_guard.c, tutorial pps_pub.c) with
   -fsyntax-only against tools/qnx_stub, a hand-written header stub of the QNX 8.0 prototypes used

Only qcc from the QNX SDP 8.0 really builds rt_qnx.c; the stub catches typos and type errors early.
"""
from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SRC = REPO / "target" / "src"
GEN = REPO / "target" / "generated"
TESTS = REPO / "target" / "tests"
ZIG = [sys.executable, "-m", "ziglang", "cc"]
WARN = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", f"-I{SRC}", f"-I{GEN}"]


def run(cmd: list[str]) -> None:
    print("+", " ".join(str(c) for c in cmd[3:]) if cmd[:3] == ZIG[:3] else " ".join(map(str, cmd)))
    subprocess.run([str(c) for c in cmd], check=True)


def main() -> int:
    out = REPO / "build" / "host-check"
    out.mkdir(parents=True, exist_ok=True)
    exe = out / ("test_core.exe" if os.name == "nt" else "test_core")
    target = ["-target", "x86_64-windows-gnu"] if os.name == "nt" else []
    run(ZIG + target + WARN + ["-O1", "-o", exe, TESTS / "test_core.c", SRC / "ppsio.c", SRC / "guard_core.c",
                               SRC / "vehicle_model.c", SRC / "gateway_core.c", SRC / "broker_core.c", SRC / "vss_policy.c",
                               GEN / "vss_signals.c", "-lm"])
    run([exe])
    common = [SRC / "ppsio.c", SRC / "guard_core.c", SRC / "vehicle_model.c", SRC / "rt_posix.c", GEN / "vss_signals.c"]
    for prog in ("vss_feeder", "vss_guard", "vss_gateway", "cpu_hog"):
        extra = [SRC / "gateway_core.c"] if prog == "vss_gateway" else []
        run(ZIG + ["-target", "x86_64-linux-musl"] + WARN + ["-O2", "-o", out / prog, SRC / f"{prog}.c"] + common +
            extra + ["-lpthread", "-lm"])
    # vsbrokerd.c is QNX-only (resource manager); its portable core is built and tested above and here
    run(ZIG + ["-target", "x86_64-linux-musl"] + WARN + ["-O2", "-c", "-o", out / "broker_core.o", SRC / "broker_core.c"])
    run(ZIG + ["-target", "x86_64-linux-musl"] + WARN + ["-O2", "-c", "-o", out / "vss_policy.o", SRC / "vss_policy.c"])
    tut = REPO / "tutorial" / "code"
    run(ZIG + ["-target", "x86_64-linux-musl"] + WARN + ["-O2", "-o", out / "pps_sub", tut / "pps_sub.c"])
    # 3. syntax/type check of the QNX-only code against tools/qnx_stub (prototypes transcribed from the
    #    QNX SDP 8.0 library reference). Catches wrong argument counts/types; not a substitute for qcc.
    qnx = ZIG + ["-target", "x86_64-linux-musl", "-c", "-D__QNX__", "-D_QNX_SOURCE",
                 f"-I{REPO / 'tools' / 'qnx_stub'}"] + WARN
    for src in (SRC / "rt_qnx.c", SRC / "vss_guard.c", tut / "pps_pub.c"):   # vss_guard: slog2 compiled in
        run(qnx + ["-o", out / f"stubcheck_{src.stem}.o", src])
    print(f"OK: host tests passed and all target programs compile cleanly (artifacts in {out})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
