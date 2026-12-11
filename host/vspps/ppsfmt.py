"""Encoder/decoder for the QNX PPS (Persistent Publish/Subscribe) text format.

A PPS object read looks like::

    @Vehicle.Powertrain
    Range:n:412.5
    note::hello world
    -OldAttribute

Each attribute line is ``name:encoding:value``. Encodings used here:
``""`` (string), ``n`` (number), ``b`` (boolean), ``json``. A line starting with
``-`` deletes an attribute; ``-@obj`` deletes an object. Reading a directory's
``.all`` special object returns several ``@obj`` blocks.

This module mirrors target/src/ppsio.c so host tests document the exact wire format.
"""
from __future__ import annotations

import json
import math
from dataclasses import dataclass, field
from typing import Any


class PPSFormatError(ValueError):
    pass


@dataclass
class PPSBlock:
    obj: str
    attrs: dict[str, Any] = field(default_factory=dict)
    deleted_attrs: list[str] = field(default_factory=list)
    deleted: bool = False
    created: bool = False


def _fmt_number(v: float) -> str:
    if isinstance(v, bool):
        raise PPSFormatError("bool is not a number")
    if isinstance(v, int):
        return str(v)
    if not math.isfinite(v):
        raise PPSFormatError("non-finite numbers cannot be published")
    if float(v).is_integer() and abs(v) < 1e15:
        return str(int(v))
    return repr(round(float(v), 6))


def encode_attr(name: str, value: Any) -> str:
    """Return one PPS attribute line (with trailing newline)."""
    if not name or any(c in name for c in ":\n@") or name.startswith(("-", "+", "#", "[")):
        raise PPSFormatError(f"illegal attribute name {name!r}")
    if isinstance(value, bool):
        return f"{name}:b:{'true' if value else 'false'}\n"
    if isinstance(value, (int, float)):
        return f"{name}:n:{_fmt_number(value)}\n"
    if isinstance(value, str):
        if "\n" in value:
            return f"{name}:json:{json.dumps(value)}\n"
        return f"{name}::{value}\n"
    return f"{name}:json:{json.dumps(value, separators=(',', ':'))}\n"


def encode_write(attrs: dict[str, Any]) -> str:
    """Body to write() to an open PPS object to publish several attributes atomically."""
    return "".join(encode_attr(k, v) for k, v in attrs.items())


def encode_object(obj: str, attrs: dict[str, Any]) -> str:
    """Full object as PPS returns it on read (used by the mock and tests)."""
    return f"@{obj}\n" + encode_write(attrs)


def _decode_value(enc: str, raw: str) -> Any:
    if enc == "":
        return raw
    if enc == "n":
        try:
            f = float(raw)
        except ValueError as e:
            raise PPSFormatError(f"bad number {raw!r}") from e
        return int(f) if f.is_integer() and "." not in raw and "e" not in raw.lower() else f
    if enc == "b":
        if raw in ("true", "false"):
            return raw == "true"
        raise PPSFormatError(f"bad boolean {raw!r}")
    if enc == "json":
        return json.loads(raw)
    # b64 and custom encodings are passed through untouched
    return raw


def decode(text: str) -> list[PPSBlock]:
    """Decode the result of one or more PPS reads into blocks."""
    blocks: list[PPSBlock] = []
    cur: PPSBlock | None = None
    for line in text.split("\n"):
        if not line:
            continue
        if line[0] in "@+#" or line.startswith("-@"):
            created = line[0] == "+"
            deleted = line.startswith("-@")
            name = line[2:] if deleted else line[1:]
            if line[0] in "+#" and name.startswith("@"):
                name = name[1:]
            cur = PPSBlock(obj=name, deleted=deleted, created=created)
            blocks.append(cur)
            continue
        if cur is None:
            raise PPSFormatError("attribute line before any @object line")
        if line[0] == "-":
            cur.deleted_attrs.append(line[1:])
            continue
        parts = line.split(":", 2)
        if len(parts) != 3:
            raise PPSFormatError(f"malformed attribute line {line!r}")
        name, enc, raw = parts
        cur.attrs[name] = _decode_value(enc, raw)
    return blocks
