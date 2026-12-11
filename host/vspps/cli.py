"""vspps command line: gen | lint | mock."""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

from . import codegen, vss

REPO = Path(__file__).resolve().parents[2]
DEFAULT_SPEC = REPO / "spec" / "vss_subset.json"
DEFAULT_OUT = REPO / "target" / "generated"


def cmd_lint(args) -> int:
    sigs = vss.load(args.spec)
    issues = vss.lint(sigs)
    for sev, path, msg in issues:
        print(f"{sev.upper():7} {path}: {msg}")
    errors = sum(1 for i in issues if i[0] == "error")
    print(f"{len(sigs)} signals in {len(vss.objects(sigs))} PPS objects; "
          f"{errors} error(s), {len(issues) - errors} warning(s)")
    return 1 if errors else 0


def cmd_gen(args) -> int:
    sigs = vss.load(args.spec)
    errors = [i for i in vss.lint(sigs) if i[0] == "error"]
    if errors:
        for _, path, msg in errors:
            print(f"ERROR {path}: {msg}", file=sys.stderr)
        return 1
    for p in codegen.write_all(sigs, Path(args.spec), Path(args.out)):
        print(f"wrote {p}")
    return 0


def cmd_mock(args) -> int:
    from .mock import serve
    serve(vss.load(args.spec), args.host, args.port)
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="vspps", description="COVESA VSS on a PPS-compatible QNX broker - host tools")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("lint", help="check a VSS spec for PPS/real-time problems")
    p.add_argument("--spec", default=str(DEFAULT_SPEC))
    p.set_defaults(fn=cmd_lint)
    p = sub.add_parser("gen", help="generate the C signal table + PPS layout for the QNX target")
    p.add_argument("--spec", default=str(DEFAULT_SPEC))
    p.add_argument("--out", default=str(DEFAULT_OUT))
    p.set_defaults(fn=cmd_gen)
    p = sub.add_parser("mock", help="run the cockpit against a host simulation (no QNX needed)")
    p.add_argument("--spec", default=str(DEFAULT_SPEC))
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8080)
    p.set_defaults(fn=cmd_mock)
    args = ap.parse_args(argv)
    return args.fn(args)
