"""Host mock of the QNX side: vss_feeder + PPS + vss_guard + vss_gateway in one Python process.

It serves exactly the HTTP/SSE API of target/src/vss_gateway.c so the cockpit (web/index.html)
and the codelab can be previewed on Windows/macOS/Linux with no QNX installed. It is clearly
labelled as mock mode in the cockpit; timing numbers it reports are host (non-real-time) numbers.
"""
from __future__ import annotations

import json
import math
import queue
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from . import ppsfmt
from .sim import FAULTS, Guard, VehicleModel
from .vss import Signal, objects

WEB_DIR = Path(__file__).resolve().parents[2] / "web"
TICK_HZ = 100


def _percentile(values: list[float], p: float) -> float:
    if not values:
        return 0.0
    s = sorted(values)
    return s[min(len(s) - 1, int(p / 100.0 * len(s)))]


def _changed(old, new) -> bool:
    """PPS compares encoded text, so True and 1 differ even though they are == in Python."""
    return type(old) is not type(new) or old != new


class MockBus:
    """In-process stand-in for the /pps/vss directory."""

    def __init__(self, signals: list[Signal]):
        self.signals = signals
        self.by_path = {s.path: s for s in signals}
        self.objs = objects(signals)
        self.state: dict[str, dict] = {}
        self.subs: list[queue.Queue] = []
        self.lock = threading.Lock()
        self.model = VehicleModel()
        self.guard = Guard(signals)
        self.alert_count = 0
        self.lat_us: list[float] = []
        self.jitter_us: list[float] = []
        self.overruns = 0
        self.seq = 0
        self.running = True
        for s in signals:
            if s.kind in ("attribute", "actuator") and s.default is not None:
                self.state.setdefault(s.obj, {})[s.attr] = s.default
        self.state["VSPPS.Control"] = {"fault": "none"}
        self.state["VSPPS.Alerts"] = {"count": 0}

    # -- PPS-like primitives -------------------------------------------------
    def publish(self, obj: str, attrs: dict) -> None:
        # round-trip through the real PPS text codec so the mock exercises the wire format
        text = ppsfmt.encode_object(obj, attrs)
        block = ppsfmt.decode(text)[0]
        with self.lock:
            cur = self.state.setdefault(obj, {})
            # Like a PPS `?delta` / `.all?wait,delta` subscriber, listeners only get attributes whose
            # value changed. A steady sensor therefore disappears from the stream after its first value.
            delta = {k: v for k, v in block.attrs.items() if k not in cur or _changed(cur[k], v)}
            cur.update(block.attrs)
            subs = list(self.subs)
        if not delta:
            return
        msg = {"o": obj, "a": delta}
        for q in subs:
            try:
                q.put_nowait(msg)
            except queue.Full:
                pass
        if not obj.startswith("VSPPS."):
            self._guard(obj, delta)

    def subscribe(self) -> queue.Queue:
        q: queue.Queue = queue.Queue(maxsize=2000)
        with self.lock:
            self.subs.append(q)
        return q

    def unsubscribe(self, q: queue.Queue) -> None:
        with self.lock:
            if q in self.subs:
                self.subs.remove(q)

    def snapshot(self) -> dict:
        with self.lock:
            return json.loads(json.dumps(self.state))

    # -- guard ---------------------------------------------------------------
    def _guard(self, obj: str, attrs: dict) -> None:
        t = attrs.get("_ts", time.monotonic_ns()) / 1e9
        now_ns = time.monotonic_ns()
        if "_ts" in attrs:
            self.lat_us.append((now_ns - attrs["_ts"]) / 1000.0)
            self.lat_us = self.lat_us[-5000:]
        if "_seq" in attrs:
            self.guard.seq(obj, attrs["_seq"])
        for attr, val in attrs.items():
            for a in self.guard.update(obj, attr, val, t):
                self._alert(a)
        if "_ts" in attrs:
            self.guard.touch(obj, t)

    def _alert(self, a) -> None:
        self.alert_count += 1
        self.publish("VSPPS.Alerts", {"count": self.alert_count, "last": a.message,
                                      "last_path": a.path, "last_kind": a.kind})

    # -- feeder loop ---------------------------------------------------------
    def run_feeder(self) -> None:
        period = 1.0 / TICK_HZ
        rates = {o: max((s.rate_hz for s in sigs if s.kind == "sensor"), default=0) for o, sigs in self.objs.items()}
        tick = 0
        next_t = time.perf_counter()
        last_stats = time.monotonic()
        while self.running:
            next_t += period
            now = time.perf_counter()
            if now < next_t:
                time.sleep(next_t - now)
            late_us = (time.perf_counter() - next_t) * 1e6
            self.jitter_us.append(abs(late_us))
            self.jitter_us = self.jitter_us[-2000:]
            if late_us > period * 1e6:
                self.overruns += 1
            ctl = self.state.get("VSPPS.Control", {})
            if ctl.get("fault", "none") != self.model.fault:
                self.model.set_fault(ctl.get("fault", "none"))
            act = self.state.get("Vehicle.Cabin.HVAC.Station.Row1.Driver", {})
            self.model.hvac_target = float(act.get("Temperature", 21))
            values = self.model.step(period)
            tick += 1
            for obj, sigs in self.objs.items():
                r = rates[obj]
                if r <= 0 or tick % max(1, round(TICK_HZ / r)) != 0:
                    continue
                if obj == "Vehicle.Chassis.SteeringWheel" and self.model.fault == "stale_steering":
                    continue
                attrs = {s.attr: values[s.path] for s in sigs if s.path in values}
                if attrs:
                    self.seq += 1
                    attrs["_ts"] = time.monotonic_ns()
                    attrs["_seq"] = self.seq
                    self.publish(obj, attrs)
            for a in self.guard.check_stale(time.monotonic()):
                self._alert(a)
            if time.monotonic() - last_stats >= 1.0:
                last_stats = time.monotonic()
                self.publish("VSPPS.Feeder", {"period_us": int(period * 1e6), "priority": 0, "mode": "mock-host",
                                              "jitter_max_us": int(max(self.jitter_us, default=0)),
                                              "jitter_p99_us": int(_percentile(self.jitter_us, 99)),
                                              "overruns": self.overruns})
                self.publish("VSPPS.Latency", {"samples": len(self.lat_us), "mode": "mock-host",
                                               "p50_us": int(_percentile(self.lat_us, 50)),
                                               "p99_us": int(_percentile(self.lat_us, 99)),
                                               "max_us": int(max(self.lat_us, default=0))})

    # -- gateway write path ---------------------------------------------------
    def set_actuator(self, path: str, value) -> tuple[bool, str]:
        sig = self.by_path.get(path)
        if sig is None:
            return False, "unknown signal"
        if sig.kind != "actuator":
            return False, f"{path} is a {sig.kind}; only actuators are writable"
        if sig.datatype == "boolean":
            if not isinstance(value, bool):
                return False, "expected boolean"
        else:
            if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
                return False, "expected number"   # json.loads accepts NaN/Infinity; PPS must never see them
            if (sig.min is not None and value < sig.min) or (sig.max is not None and value > sig.max):
                return False, f"out of range [{sig.min}, {sig.max}]"
        self.publish(sig.obj, {sig.attr: value})
        return True, "ok"


def make_handler(bus: MockBus):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):  # keep the console quiet
            pass

        def _send(self, code: int, body: bytes, ctype: str = "application/json") -> None:
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _json(self, code: int, obj) -> None:
            self._send(code, json.dumps(obj).encode())

        def do_GET(self):
            if self.path in ("/", "/index.html"):
                self._send(200, (WEB_DIR / "index.html").read_bytes(), "text/html; charset=utf-8")
            elif self.path == "/api/spec":
                self._json(200, {"root": "/pps/vss", "mode": "mock", "faults": list(FAULTS),
                                 "signals": [s.to_dict() for s in bus.signals]})
            elif self.path == "/api/snapshot":
                self._json(200, bus.snapshot())
            elif self.path == "/api/stream":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()
                q = bus.subscribe()
                try:
                    self.wfile.write(b'event: hello\ndata: {"mode":"mock","root":"/pps/vss"}\n\n')
                    while bus.running:
                        try:
                            msg = q.get(timeout=1.0)
                        except queue.Empty:
                            self.wfile.write(b": keepalive\n\n")
                            continue
                        self.wfile.write(b"event: pps\ndata: " + json.dumps(msg, separators=(",", ":")).encode() + b"\n\n")
                        self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                    pass
                finally:
                    bus.unsubscribe(q)
                    self.close_connection = True
            else:
                self._json(404, {"error": "not found"})

        def do_POST(self):
            try:
                n = int(self.headers.get("Content-Length", 0))
                body = json.loads(self.rfile.read(n) or b"{}")
            except (ValueError, json.JSONDecodeError):
                return self._json(400, {"ok": False, "error": "bad json"})
            if not isinstance(body, dict):
                return self._json(400, {"ok": False, "error": "expected a JSON object"})
            if self.path == "/api/set":
                ok, msg = bus.set_actuator(body.get("path", ""), body.get("value"))
                return self._json(200 if ok else 400, {"ok": ok, "error": None if ok else msg})
            if self.path == "/api/fault":
                f = body.get("fault", "")
                if f not in FAULTS:
                    return self._json(400, {"ok": False, "error": "unknown fault"})
                bus.publish("VSPPS.Control", {"fault": f})
                return self._json(200, {"ok": True})
            self._json(404, {"error": "not found"})

    return Handler


def serve(signals: list[Signal], host: str = "127.0.0.1", port: int = 8080) -> None:
    bus = MockBus(signals)
    th = threading.Thread(target=bus.run_feeder, daemon=True)
    th.start()
    httpd = ThreadingHTTPServer((host, port), make_handler(bus))
    httpd.daemon_threads = True
    print(f"VSPPS mock gateway on http://{host}:{port}/  (MOCK MODE: no QNX, host timing only). Ctrl+C to stop.")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        bus.running = False
        httpd.server_close()
