"""Vehicle model and signal guard. Same equations as target/src/vehicle_model.c and
target/src/guard_core.c, so the host mock behaves like the QNX target (minus real-time timing)."""
from __future__ import annotations

import math
from dataclasses import dataclass, field

from .vss import Signal

# Target speed profile (seconds, km/h); repeats every 120 s.
CYCLE = [(0, 0), (10, 50), (30, 50), (40, 0), (45, 0), (60, 90), (90, 90), (100, 30), (110, 30), (120, 0)]
CYCLE_LEN = 120.0
MASS_KG = 1800.0
PACK_KWH = 75.0
FAULTS = ("none", "speed_spike", "tire_leak", "stale_steering")


def cycle_speed(t: float) -> float:
    t = t % CYCLE_LEN
    for (t0, v0), (t1, v1) in zip(CYCLE, CYCLE[1:]):
        if t0 <= t <= t1:
            return v0 + (v1 - v0) * (t - t0) / (t1 - t0) if t1 > t0 else v1
    return 0.0


def clamp(x: float, lo: float, hi: float) -> float:
    return lo if x < lo else hi if x > hi else x


@dataclass
class VehicleModel:
    t: float = 0.0
    speed: float = 0.0
    soc: float = 80.0
    odo: float = 12000.0
    cabin: float = 31.0
    batt_temp: float = 28.0
    tire_fl: float = 240.0
    hvac_target: float = 21.0
    low_beam: bool = False
    fault: str = "none"
    _spike_left: float = 0.0   # seconds of injected spike remaining (~100 ms: visible at any publish rate)
    out: dict = field(default_factory=dict)

    def set_fault(self, fault: str) -> None:
        if fault not in FAULTS:
            raise ValueError(f"unknown fault {fault!r}")
        self.fault = fault
        if fault == "speed_spike":
            self._spike_left = 0.095
        if fault != "tire_leak":
            self.tire_fl = 240.0

    def step(self, dt: float) -> dict[str, object]:
        self.t += dt
        prev = self.speed
        # follows the target profile with a 1.5 s lag so acceleration, pedals and power stay continuous
        self.speed = max(0.0, self.speed + (cycle_speed(self.t) - self.speed) * (dt / 1.5))
        accel_kmhs = (self.speed - prev) / dt if dt > 0 else 0.0
        v = self.speed / 3.6
        a = accel_kmhs / 3.6
        p_kw = (MASS_KG * a * v + 0.5 * 1.2 * 0.6 * 2.3 * v ** 3 + MASS_KG * 9.81 * 0.01 * v) / 1000.0 + 0.4
        p_kw = clamp(p_kw, -150.0, 250.0)
        volt = 340.0 + 0.6 * self.soc
        current = p_kw * 1000.0 / volt
        volt -= 0.03 * current
        self.soc = clamp(self.soc - p_kw * dt / 3600.0 / PACK_KWH * 100.0, 0.0, 100.0)
        self.odo += v * dt / 1000.0
        self.cabin += (self.hvac_target - self.cabin) * dt / 60.0
        self.batt_temp += ((25.0 + abs(p_kw) * 0.08) - self.batt_temp) * dt / 120.0
        demand = accel_kmhs * 8.0 + self.speed * 0.15   # continuous: + accelerator, - brake
        accel_pedal = clamp(demand, 0, 100)
        brake = clamp(-demand * 1.2, 0, 100)
        steer = 30.0 * math.sin(2 * math.pi * self.t / 17.0) * clamp((self.speed - 5.0) / 10.0, 0.0, 1.0)
        if self.fault == "tire_leak":
            self.tire_fl = max(0.0, self.tire_fl - 8.0 * dt)
        speed_out = self.speed
        if self._spike_left > 0:
            speed_out = self.speed + 120.0
            self._spike_left -= dt
        self.out = {
            "Vehicle.Speed": round(speed_out, 2),
            "Vehicle.TraveledDistance": round(self.odo, 3),
            "Vehicle.Powertrain.Range": round(self.soc / 100.0 * PACK_KWH / 0.16, 1),
            "Vehicle.Powertrain.ElectricMotor.Speed": int(self.speed * 72.3),
            "Vehicle.Powertrain.ElectricMotor.Power": round(p_kw, 2),
            "Vehicle.Powertrain.TractionBattery.CurrentVoltage": round(volt, 1),
            "Vehicle.Powertrain.TractionBattery.CurrentCurrent": round(current, 1),
            "Vehicle.Powertrain.TractionBattery.StateOfCharge.Current": round(self.soc, 3),
            "Vehicle.Powertrain.TractionBattery.Temperature.Average": round(self.batt_temp, 2),
            "Vehicle.Powertrain.Transmission.SelectedGear": 1 if self.speed > 0.5 else 0,
            "Vehicle.Chassis.SteeringWheel.Angle": int(round(steer)),
            "Vehicle.Chassis.Accelerator.PedalPosition": int(round(accel_pedal)),
            "Vehicle.Chassis.Brake.PedalPosition": int(round(brake)),
            "Vehicle.Chassis.Tires.FrontLeftPressure": int(round(self.tire_fl)),
            "Vehicle.Chassis.Tires.FrontRightPressure": 241,
            "Vehicle.Chassis.Tires.RearLeftPressure": 236,
            "Vehicle.Chassis.Tires.RearRightPressure": 237,
            "Vehicle.ADAS.ABS.IsEngaged": brake > 60,
            "Vehicle.Exterior.AirTemperature": 31.0,
            "Vehicle.Cabin.HVAC.AmbientAirTemperature": round(self.cabin, 2),
        }
        return self.out


@dataclass
class Alert:
    kind: str   # RANGE | RATE | STALE | TYPE | UNKNOWN
    path: str
    message: str
    t: float


class Guard:
    """Validates PPS updates against the generated signal table."""

    def __init__(self, signals: list[Signal], stale_floor_s: float = 0.25):
        self.by_obj_attr = {(s.obj, s.attr): s for s in signals}
        self.last: dict[str, tuple[float, float]] = {}   # path -> (value, t)
        self.stale_reported: set[str] = set()
        self.rate_base: set[str] = set()   # paths whose last value may be used for the rate check
        self.last_seq: dict[str, int] = {}   # obj -> last _seq
        self.stale_floor_s = stale_floor_s
        self.alerts: list[Alert] = []

    def _raise(self, kind: str, path: str, msg: str, t: float) -> Alert:
        a = Alert(kind, path, msg, t)
        self.alerts.append(a)
        return a

    def update(self, obj: str, attr: str, value, t: float) -> list[Alert]:
        if attr.startswith("_") or obj.startswith("VSPPS."):
            return []
        sig = self.by_obj_attr.get((obj, attr))
        if sig is None:
            return [self._raise("UNKNOWN", f"{obj}.{attr}", "attribute not in VSS spec", t)]
        out: list[Alert] = []
        if sig.datatype == "boolean":
            if not isinstance(value, bool):
                out.append(self._raise("TYPE", sig.path, f"expected boolean, got {value!r}", t))
            self.last[sig.path] = (0.0, t)
            self.stale_reported.discard(sig.path)
            return out
        if sig.datatype == "string":
            self.last[sig.path] = (0.0, t)
            return out
        if isinstance(value, bool) or not isinstance(value, (int, float)):
            return [self._raise("TYPE", sig.path, f"expected number, got {value!r}", t)]
        v = float(value)
        if sig.min is not None and v < sig.min:
            out.append(self._raise("RANGE", sig.path, f"{v:g} {sig.unit} below min {sig.min}", t))
        if sig.max is not None and v > sig.max:
            out.append(self._raise("RANGE", sig.path, f"{v:g} {sig.unit} above max {sig.max}", t))
        prev = self.last.get(sig.path)
        if prev is not None and sig.max_rate is not None and sig.path in self.rate_base:
            dt = t - prev[1]
            if dt > 0:
                rate = abs(v - prev[0]) / dt
                if rate > sig.max_rate:
                    out.append(self._raise("RATE", sig.path,
                                           f"changed {rate:.0f} {sig.unit}/s, limit {sig.max_rate}", t))
        self.last[sig.path] = (v, t)
        self.rate_base.add(sig.path)
        self.stale_reported.discard(sig.path)
        return out

    def seq(self, obj: str, seq: int) -> bool:
        """Publisher session check (guard_object_seq in guard_core.c): a _seq that does not increase means
        the publisher restarted, so the rate baselines of the object's signals are dropped. Call before update()."""
        prev = self.last_seq.get(obj)
        self.last_seq[obj] = seq
        if prev is None or seq > prev:
            return False
        for (o, _attr), sig in self.by_obj_attr.items():
            if o == obj:
                self.rate_base.discard(sig.path)
        return True

    def touch(self, obj: str, t: float) -> None:
        """Heartbeat for a block of `obj` that carried the publisher's _ts (see guard_touch_object in
        target/src/guard_core.c). PPS delta mode omits attributes whose value did not change, so the
        block proves the publisher is alive even when it lists no signal. Call after update()."""
        for (o, _attr), sig in self.by_obj_attr.items():
            if o != obj or sig.kind != "sensor" or sig.path not in self.last:
                continue
            v, last_t = self.last[sig.path]
            if t > last_t:
                self.last[sig.path] = (v, t)
            self.stale_reported.discard(sig.path)

    def check_stale(self, t: float) -> list[Alert]:
        out = []
        for sig in self.by_obj_attr.values():
            if sig.kind != "sensor" or sig.rate_hz <= 0 or sig.path not in self.last:
                continue
            limit = max(3.0 / sig.rate_hz, self.stale_floor_s)
            age = t - self.last[sig.path][1]
            if age > limit and sig.path not in self.stale_reported:
                self.stale_reported.add(sig.path)
                out.append(self._raise("STALE", sig.path,
                                       f"no update for {age * 1000:.0f} ms (limit {limit * 1000:.0f} ms)", t))
        return out
