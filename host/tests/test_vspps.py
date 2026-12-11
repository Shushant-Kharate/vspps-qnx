import json
import sys
import threading
import time
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from vspps import codegen, ppsfmt, vss  # noqa: E402
from vspps.cli import DEFAULT_SPEC, main as cli_main  # noqa: E402
from vspps.mock import MockBus, make_handler  # noqa: E402
from vspps.sim import Guard, VehicleModel, cycle_speed  # noqa: E402

SIGNALS = vss.load(DEFAULT_SPEC)


# ---------------------------------------------------------------- PPS format
def test_encode_types():
    assert ppsfmt.encode_attr("Speed", 42.5) == "Speed:n:42.5\n"
    assert ppsfmt.encode_attr("Rpm", 3615) == "Rpm:n:3615\n"
    assert ppsfmt.encode_attr("On", True) == "On:b:true\n"
    assert ppsfmt.encode_attr("VIN", "ABC") == "VIN::ABC\n"
    assert ppsfmt.encode_attr("x", {"a": 1}) == 'x:json:{"a":1}\n'
    assert ppsfmt.encode_attr("multi", "a\nb") == 'multi:json:"a\\nb"\n'


@pytest.mark.parametrize("bad", ["", "a:b", "-x", "@x", "a\nb"])
def test_encode_rejects_bad_names(bad):
    with pytest.raises(ppsfmt.PPSFormatError):
        ppsfmt.encode_attr(bad, 1)


def test_encode_rejects_nan():
    with pytest.raises(ppsfmt.PPSFormatError):
        ppsfmt.encode_attr("x", float("nan"))


def test_decode_delta_stream():
    text = "@Vehicle\nSpeed:n:42.5\nnote::a:b:c\n-Old\n+@Vehicle.Cabin\nIsOn:b:true\n-@Gone\n"
    blocks = ppsfmt.decode(text)
    assert [b.obj for b in blocks] == ["Vehicle", "Vehicle.Cabin", "Gone"]
    assert blocks[0].attrs == {"Speed": 42.5, "note": "a:b:c"}
    assert blocks[0].deleted_attrs == ["Old"]
    assert blocks[1].created and blocks[1].attrs == {"IsOn": True}
    assert blocks[2].deleted


def test_roundtrip():
    attrs = {"Speed": 12.25, "Gear": 1, "On": False, "VIN": "X1"}
    assert ppsfmt.decode(ppsfmt.encode_object("O", attrs))[0].attrs == attrs


@pytest.mark.parametrize("bad", ["Speed:n:1\n", "@O\nnocolons\n", "@O\nx:n:abc\n", "@O\nx:b:yes\n"])
def test_decode_errors(bad):
    with pytest.raises(ppsfmt.PPSFormatError):
        ppsfmt.decode(bad)


# ---------------------------------------------------------------- VSS + lint + codegen
def test_spec_mapping():
    by = {s.path: s for s in SIGNALS}
    s = by["Vehicle.Powertrain.TractionBattery.StateOfCharge.Current"]
    assert (s.obj, s.attr, s.kind) == ("Vehicle.Powertrain.TractionBattery.StateOfCharge", "Current", "sensor")
    assert by["Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature"].kind == "actuator"
    assert len(SIGNALS) == 23


def test_bundled_spec_is_clean():
    assert vss.lint(SIGNALS) == []


def test_lint_catches_problems():
    tree = {"Vehicle": {"type": "branch", "children": {
        "A": {"type": "actuator", "datatype": "float", "unit": "x"},
        "S": {"type": "sensor", "datatype": "float"},
        "_ts": {"type": "sensor", "datatype": "int8", "x-vspps-rate-hz": 1},
        "R": {"type": "sensor", "datatype": "uint8", "min": 5, "max": 1, "x-vspps-rate-hz": 5000},
        "Q": {"type": "sensor", "datatype": "float128", "x-vspps-rate-hz": 1},
    }}}
    msgs = {(sev, path.split(".")[-1], msg.split(":")[0]) for sev, path, msg in vss.lint(vss.load_tree(tree))}
    assert ("error", "A", "actuator without min/max") in msgs
    assert ("warning", "S", "sensor without x-vspps-rate-hz") in msgs
    assert ("error", "_ts", "leaf name collides with VSPPS reserved attribute") in msgs
    assert ("error", "R", "min > max") in msgs
    assert any(m[1] == "R" and m[2].startswith("rate above 1 kHz") for m in msgs)
    assert any(m[1] == "Q" and m[2].startswith("unsupported datatype") for m in msgs)


def test_codegen_is_up_to_date(tmp_path):
    """target/generated must match what `vspps gen` produces from the bundled spec."""
    codegen.write_all(SIGNALS, DEFAULT_SPEC, tmp_path)
    repo_gen = Path(__file__).resolve().parents[2] / "target" / "generated"
    for name in ("vss_signals.h", "vss_signals.c", "PPS_LAYOUT.md"):
        assert (tmp_path / name).read_text() == (repo_gen / name).read_text(), f"{name} stale: run `vspps gen`"


def test_codegen_ids():
    h = codegen.gen_header(SIGNALS, "x")
    assert "VSS_ID_VEHICLE_SPEED = 0," in h
    assert "VSS_ID_VEHICLE_CABIN_HVAC_STATION_ROW1_DRIVER_TEMPERATURE" in h
    assert f"VSS_SIGNAL_COUNT = {len(SIGNALS)}" in h


def test_cli_lint_and_gen(tmp_path, capsys):
    assert cli_main(["lint"]) == 0
    assert "0 error(s)" in capsys.readouterr().out
    assert cli_main(["gen", "--out", str(tmp_path)]) == 0
    assert (tmp_path / "vss_signals.c").exists()


# ---------------------------------------------------------------- model + guard
def test_cycle():
    assert cycle_speed(5) == pytest.approx(25)
    assert cycle_speed(125) == pytest.approx(25)


def _feed(model, guard, seconds, t0=0.0):
    by = {s.path: s for s in SIGNALS}
    steps = int(seconds * 100)
    for k in range(1, steps + 1):
        out = model.step(0.01)
        t = t0 + k * 0.01
        for path, v in out.items():
            s = by[path]
            div = max(1, round(100 / s.rate_hz)) if s.rate_hz else 1
            if k % div == 0:
                guard.update(s.obj, s.attr, v, t)
    return t0 + steps * 0.01


def test_healthy_vehicle_raises_no_alerts():
    g = Guard(SIGNALS)
    _feed(VehicleModel(), g, 240)
    assert g.alerts == []


def test_faults_are_detected():
    m, g = VehicleModel(), Guard(SIGNALS)
    t = _feed(m, g, 20)
    m.set_fault("speed_spike")
    t = _feed(m, g, 1, t)
    assert any(a.kind == "RATE" and a.path == "Vehicle.Speed" for a in g.alerts)
    m.set_fault("tire_leak")
    _feed(m, g, 15, t)
    assert any(a.kind == "RANGE" and "FrontLeftPressure" in a.path for a in g.alerts)


def test_stale_detection_once():
    g = Guard(SIGNALS)
    g.update("Vehicle", "Speed", 10.0, 1.0)
    assert g.check_stale(1.2) == []
    assert [a.kind for a in g.check_stale(1.3)] == ["STALE"]
    assert g.check_stale(1.5) == []
    g.update("Vehicle", "Speed", 10.0, 1.6)
    assert [a.kind for a in g.check_stale(2.0)] == ["STALE"]


def test_guard_type_and_unknown():
    g = Guard(SIGNALS)
    assert g.update("Vehicle", "Speed", True, 0)[0].kind == "TYPE"
    assert g.update("Vehicle", "Nope", 1, 0)[0].kind == "UNKNOWN"
    assert g.update("Vehicle", "_ts", 1, 0) == []


def _feed_delta(model, guard, seconds, touch=True, silent_obj=None, silent_after=None):
    """Feed the guard like a real `.all?wait,delta` subscriber: only changed values, plus _ts per block."""
    objs = vss.objects(SIGNALS)
    rates = {o: max((s.rate_hz for s in sigs if s.kind == "sensor"), default=0) for o, sigs in objs.items()}
    last: dict[str, str] = {}
    for k in range(1, int(seconds * 100) + 1):
        out = model.step(0.01)
        t = k * 0.01
        for o, sigs in objs.items():
            if rates[o] <= 0 or k % max(1, round(100 / rates[o])):
                continue
            if o == silent_obj and silent_after is not None and t > silent_after:
                continue
            for s in sigs:
                if s.path not in out:
                    continue
                text = ppsfmt.encode_attr(s.attr, out[s.path])
                if last.get(s.path) == text:
                    continue
                last[s.path] = text
                guard.update(o, s.attr, out[s.path], t)
            if touch:
                guard.touch(o, t)
        if k % 5 == 0:
            guard.check_stale(t)


def test_delta_mode_without_heartbeat_gives_false_stale():
    """Regression for the red-team finding: PPS delta mode omits unchanged values."""
    g = Guard(SIGNALS)
    _feed_delta(VehicleModel(), g, 60, touch=False)
    assert any(a.kind == "STALE" for a in g.alerts)


def test_delta_mode_with_heartbeat_is_silent_and_still_catches_silence():
    g = Guard(SIGNALS)
    _feed_delta(VehicleModel(), g, 240)
    assert g.alerts == []
    g = Guard(SIGNALS)
    _feed_delta(VehicleModel(), g, 30, silent_obj="Vehicle.Chassis.SteeringWheel", silent_after=10)
    assert [(a.kind, a.path) for a in g.alerts] == [("STALE", "Vehicle.Chassis.SteeringWheel.Angle")]


def test_publisher_restart_is_a_new_session():
    """A restarted feeder resets its model; that jump must not be rated against the old session."""
    g = Guard(SIGNALS)
    o, a = "Vehicle.Cabin.HVAC", "AmbientAirTemperature"
    assert not g.seq(o, 500) and g.update(o, a, 24.0, 10.0) == []
    assert g.seq(o, 3)                                         # _seq went backwards: restart
    assert g.update(o, a, 31.0, 12.0) == []                    # 3.5 C/s across the restart: no RATE
    assert not g.seq(o, 4)
    assert [x.kind for x in g.update(o, a, 40.0, 13.0)] == ["RATE"]   # in-session jump still caught


def test_touch_refreshes_rate_baseline():
    g = Guard(SIGNALS)
    g.update("Vehicle", "Speed", 0.0, 1.0)
    g.touch("Vehicle", 5.0)
    assert g.update("Vehicle", "Speed", 30.0, 6.0) == []          # 30 km/h in 1 s: within 40
    assert [a.kind for a in g.update("Vehicle", "Speed", 100.0, 7.0)] == ["RATE"]
    g.touch("Vehicle.Exterior", 8.0)                               # never seen: nothing invented
    assert "Vehicle.Exterior.AirTemperature" not in g.last


def test_mock_publishes_deltas_like_pps():
    bus = MockBus(SIGNALS)
    q = bus.subscribe()
    bus.publish("Vehicle.Chassis.Tires", {"FrontRightPressure": 241, "_ts": 1, "_seq": 1})
    bus.publish("Vehicle.Chassis.Tires", {"FrontRightPressure": 241, "_ts": 2, "_seq": 2})
    first, second = q.get_nowait(), q.get_nowait()
    assert first["a"]["FrontRightPressure"] == 241
    assert "FrontRightPressure" not in second["a"] and second["a"]["_seq"] == 2
    bus.publish("VSPPS.Control", {"fault": "none"})                # unchanged: no event at all
    assert q.empty()


# ---------------------------------------------------------------- mock gateway API
@pytest.fixture()
def server():
    bus = MockBus(SIGNALS)
    th = threading.Thread(target=bus.run_feeder, daemon=True)
    th.start()
    httpd = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(bus))
    httpd.daemon_threads = True
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    yield f"http://127.0.0.1:{httpd.server_address[1]}", bus
    bus.running = False
    httpd.shutdown()


def _get(url):
    with urllib.request.urlopen(url, timeout=5) as r:
        return r.status, r.read()


def _post(url, obj):
    req = urllib.request.Request(url, data=json.dumps(obj).encode(), headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def test_mock_api(server):
    base, bus = server
    time.sleep(1.3)
    code, body = _get(base + "/")
    assert code == 200 and b"VSPPS Cockpit" in body
    spec = json.loads(_get(base + "/api/spec")[1])
    assert spec["mode"] == "mock" and len(spec["signals"]) == len(SIGNALS)
    snap = json.loads(_get(base + "/api/snapshot")[1])
    assert "Vehicle" in snap and "Speed" in snap["Vehicle"]
    assert "VSPPS.Feeder" in snap and snap["VSPPS.Feeder"]["mode"] == "mock-host"

    path = "Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature"
    assert _post(base + "/api/set", {"path": path, "value": 24})[0] == 200
    assert bus.snapshot()["Vehicle.Cabin.HVAC.Station.Row1.Driver"]["Temperature"] == 24
    code, body = _post(base + "/api/set", {"path": path, "value": 99})
    assert code == 400 and "range" in body["error"]
    code, body = _post(base + "/api/set", {"path": "Vehicle.Speed", "value": 1})
    assert code == 400 and "actuator" in body["error"]
    assert _post(base + "/api/fault", {"fault": "bogus"})[0] == 400

    assert _post(base + "/api/fault", {"fault": "stale_steering"})[0] == 200
    time.sleep(0.8)
    alerts = bus.snapshot()["VSPPS.Alerts"]
    assert alerts["count"] >= 1 and alerts["last_kind"] == "STALE"


def _post_raw(url, data: bytes):
    req = urllib.request.Request(url, data=data, headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def test_mock_rejects_bad_writes(server):
    """QA: NaN/Infinity (accepted by json.loads), non-object bodies and junk must give 400, never a crash."""
    base, bus = server
    path = "Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature"
    for raw in (b'{"path":"%s","value":NaN}' % path.encode(), b'{"path":"%s","value":Infinity}' % path.encode(),
                b"[1,2]", b"not json", b'{"path":"Vehicle.Body.Lights.Beam.Low.IsOn","value":1}'):
        code, body = _post_raw(base + "/api/set", raw)
        assert code == 400 and body["ok"] is False, raw
    assert _post(base + "/api/set", {"path": "Vehicle.Body.Lights.Beam.Low.IsOn", "value": True})[0] == 200
    code, _ = _post(base + "/api/nope", {})
    assert code == 404
    assert _get(base + "/api/snapshot")[0] == 200      # server still alive


def test_spec_api_matches_generated_table(server):
    base, _ = server
    spec = json.loads(_get(base + "/api/spec")[1])
    assert {s["path"] for s in spec["signals"]} == {s.path for s in SIGNALS}
    assert spec["faults"] == ["none", "speed_spike", "tire_leak", "stale_steering"]
    by = {s["path"]: s for s in spec["signals"]}
    assert by["Vehicle.Speed"]["kind"] == "sensor" and by["Vehicle.Speed"]["max"] == 250


def test_mock_sse(server):
    base, _ = server
    with urllib.request.urlopen(base + "/api/stream", timeout=5) as r:
        assert r.headers["Content-Type"] == "text/event-stream"
        lines = [r.readline().decode() for _ in range(8)]
    assert lines[0].startswith("event: hello")
    data = [json.loads(l[6:]) for l in lines if l.startswith("data: {\"o\"")]
    assert data and all("o" in d and "a" in d for d in data)
