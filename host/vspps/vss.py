"""Load a COVESA VSS tree (vss-tools JSON export layout) and map it onto PPS objects.

Mapping rule (flat, so one ``/pps/vss/.all`` subscription sees everything):
  VSS leaf  Vehicle.Powertrain.TractionBattery.StateOfCharge.Current
  -> PPS object  /pps/vss/Vehicle.Powertrain.TractionBattery.StateOfCharge
  -> attribute   Current
"""
from __future__ import annotations

import json
from dataclasses import dataclass, asdict
from pathlib import Path
from typing import Any

NUMERIC = {"int8", "uint8", "int16", "uint16", "int32", "uint32", "int64", "uint64", "float", "double"}
INTEGER = NUMERIC - {"float", "double"}
SUPPORTED = NUMERIC | {"boolean", "string"}
RESERVED_ATTRS = {"_ts", "_seq"}
LEAF_TYPES = {"sensor", "actuator", "attribute"}


@dataclass
class Signal:
    path: str
    obj: str
    attr: str
    kind: str          # sensor | actuator | attribute
    datatype: str
    unit: str = ""
    min: float | None = None
    max: float | None = None
    rate_hz: float = 0.0       # publish rate expected by the guard (0 = event driven)
    max_rate: float | None = None  # max |d value / dt| per second
    default: Any = None
    description: str = ""

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


def _walk(name: str, node: dict[str, Any], out: list[Signal]) -> None:
    t = node.get("type")
    if t == "branch":
        for child, sub in node.get("children", {}).items():
            _walk(f"{name}.{child}", sub, out)
        return
    if t not in LEAF_TYPES:
        raise ValueError(f"{name}: unknown node type {t!r}")
    obj, _, attr = name.rpartition(".")
    out.append(Signal(
        path=name, obj=obj, attr=attr, kind=t,
        datatype=node.get("datatype", ""),
        unit=node.get("unit", ""),
        min=node.get("min"), max=node.get("max"),
        rate_hz=float(node.get("x-vspps-rate-hz", 0)),
        max_rate=node.get("x-vspps-max-rate"),
        default=node.get("default"),
        description=node.get("description", ""),
    ))


def load_tree(tree: dict[str, Any]) -> list[Signal]:
    out: list[Signal] = []
    for root, node in tree.items():
        _walk(root, node, out)
    return out


def load(path: str | Path) -> list[Signal]:
    with open(path, encoding="utf-8") as f:
        return load_tree(json.load(f))


def lint(signals: list[Signal]) -> list[tuple[str, str, str]]:
    """Return (severity, path, message). severity is 'error' or 'warning'."""
    issues: list[tuple[str, str, str]] = []
    seen: set[str] = set()
    per_obj: dict[str, int] = {}
    for s in signals:
        if s.path in seen:
            issues.append(("error", s.path, "duplicate signal path"))
        seen.add(s.path)
        per_obj[s.obj] = per_obj.get(s.obj, 0) + 1
        if s.datatype not in SUPPORTED:
            issues.append(("error", s.path, f"unsupported datatype {s.datatype!r}"))
        if s.attr in RESERVED_ATTRS or s.attr.startswith("_"):
            issues.append(("error", s.path, "leaf name collides with VSPPS reserved attribute"))
        if s.min is not None and s.max is not None and s.min > s.max:
            issues.append(("error", s.path, "min > max"))
        if s.kind == "actuator" and s.datatype in NUMERIC and (s.min is None or s.max is None):
            issues.append(("error", s.path, "actuator without min/max: the gateway could not bound remote writes"))
        if s.kind == "sensor" and s.rate_hz <= 0:
            issues.append(("warning", s.path, "sensor without x-vspps-rate-hz: staleness cannot be supervised"))
        if s.rate_hz > 1000:
            issues.append(("warning", s.path, "rate above 1 kHz: consider a shared-memory channel instead of PPS"))
        if s.datatype in NUMERIC and not s.unit and s.datatype not in INTEGER:
            issues.append(("warning", s.path, "floating-point signal without unit"))
        if s.datatype in NUMERIC and s.kind == "sensor" and s.min is None and s.max is None:
            issues.append(("warning", s.path, "no range: guard can only check rate of change"))
    for obj, n in per_obj.items():
        if n > 64:
            issues.append(("warning", obj, f"{n} attributes in one PPS object; split the branch to keep deltas small"))
    return issues


def objects(signals: list[Signal]) -> dict[str, list[Signal]]:
    out: dict[str, list[Signal]] = {}
    for s in signals:
        out.setdefault(s.obj, []).append(s)
    return out
