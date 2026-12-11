# PPS layout generated from vss_subset.json

Root directory: `/pps/vss` (flat: subscribe once to `/pps/vss/.all?delta`).

| PPS object | attribute | VSS path | kind | type | unit | range | rate Hz | max dv/dt |
|---|---|---|---|---|---|---|---|---|
| `/pps/vss/Vehicle` | `Speed` | Vehicle.Speed | sensor | float | km/h | 0..250 | 50.0 | 40 |
| `/pps/vss/Vehicle` | `TraveledDistance` | Vehicle.TraveledDistance | sensor | float | km | 0.. | 1.0 |  |
| `/pps/vss/Vehicle.VehicleIdentification` | `VIN` | Vehicle.VehicleIdentification.VIN | attribute | string |  |  |  |  |
| `/pps/vss/Vehicle.Powertrain` | `Range` | Vehicle.Powertrain.Range | sensor | float | km | 0..1000 | 1.0 |  |
| `/pps/vss/Vehicle.Powertrain.ElectricMotor` | `Speed` | Vehicle.Powertrain.ElectricMotor.Speed | sensor | int32 | rpm | -20000..20000 | 50.0 | 6000 |
| `/pps/vss/Vehicle.Powertrain.ElectricMotor` | `Power` | Vehicle.Powertrain.ElectricMotor.Power | sensor | float | kW | -150..250 | 50.0 | 400 |
| `/pps/vss/Vehicle.Powertrain.TractionBattery` | `CurrentVoltage` | Vehicle.Powertrain.TractionBattery.CurrentVoltage | sensor | float | V | 250..450 | 10.0 | 80 |
| `/pps/vss/Vehicle.Powertrain.TractionBattery` | `CurrentCurrent` | Vehicle.Powertrain.TractionBattery.CurrentCurrent | sensor | float | A | -400..600 | 10.0 | 1500 |
| `/pps/vss/Vehicle.Powertrain.TractionBattery.StateOfCharge` | `Current` | Vehicle.Powertrain.TractionBattery.StateOfCharge.Current | sensor | float | percent | 0..100 | 1.0 | 1 |
| `/pps/vss/Vehicle.Powertrain.TractionBattery.Temperature` | `Average` | Vehicle.Powertrain.TractionBattery.Temperature.Average | sensor | float | celsius | -40..60 | 1.0 | 2 |
| `/pps/vss/Vehicle.Powertrain.Transmission` | `SelectedGear` | Vehicle.Powertrain.Transmission.SelectedGear | sensor | int8 |  | -1..1 | 2.0 |  |
| `/pps/vss/Vehicle.Chassis.SteeringWheel` | `Angle` | Vehicle.Chassis.SteeringWheel.Angle | sensor | int16 | degrees | -540..540 | 50.0 | 720 |
| `/pps/vss/Vehicle.Chassis.Accelerator` | `PedalPosition` | Vehicle.Chassis.Accelerator.PedalPosition | sensor | uint8 | percent | 0..100 | 50.0 | 400 |
| `/pps/vss/Vehicle.Chassis.Brake` | `PedalPosition` | Vehicle.Chassis.Brake.PedalPosition | sensor | uint8 | percent | 0..100 | 50.0 | 400 |
| `/pps/vss/Vehicle.Chassis.Tires` | `FrontLeftPressure` | Vehicle.Chassis.Tires.FrontLeftPressure | sensor | uint16 | kPa | 150..350 | 1.0 | 20 |
| `/pps/vss/Vehicle.Chassis.Tires` | `FrontRightPressure` | Vehicle.Chassis.Tires.FrontRightPressure | sensor | uint16 | kPa | 150..350 | 1.0 | 20 |
| `/pps/vss/Vehicle.Chassis.Tires` | `RearLeftPressure` | Vehicle.Chassis.Tires.RearLeftPressure | sensor | uint16 | kPa | 150..350 | 1.0 | 20 |
| `/pps/vss/Vehicle.Chassis.Tires` | `RearRightPressure` | Vehicle.Chassis.Tires.RearRightPressure | sensor | uint16 | kPa | 150..350 | 1.0 | 20 |
| `/pps/vss/Vehicle.ADAS.ABS` | `IsEngaged` | Vehicle.ADAS.ABS.IsEngaged | sensor | boolean |  |  | 10.0 |  |
| `/pps/vss/Vehicle.Exterior` | `AirTemperature` | Vehicle.Exterior.AirTemperature | sensor | float | celsius | -40..60 | 1.0 | 1 |
| `/pps/vss/Vehicle.Cabin.HVAC` | `AmbientAirTemperature` | Vehicle.Cabin.HVAC.AmbientAirTemperature | sensor | float | celsius | -40..60 | 1.0 | 2 |
| `/pps/vss/Vehicle.Cabin.HVAC.Station.Row1.Driver` | `Temperature` | Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature | actuator | float | celsius | 16..30 |  |  |
| `/pps/vss/Vehicle.Body.Lights.Beam.Low` | `IsOn` | Vehicle.Body.Lights.Beam.Low.IsOn | actuator | boolean |  |  |  |  |

VSPPS service objects (also under the root):

| object | written by | attributes |
|---|---|---|
| `VSPPS.Control` | gateway (cockpit) | `fault` = none, speed_spike, tire_leak, stale_steering |
| `VSPPS.Alerts` | vss_guard | `count`, `last`, `last_path`, `last_kind` |
| `VSPPS.Latency` | vss_guard | `samples`, `p50_us`, `p99_us`, `max_us` |
| `VSPPS.Feeder` | vss_feeder | `period_us`, `jitter_max_us`, `jitter_p99_us`, `overruns`, `priority` |

Every object written by vss_feeder also carries `_ts` (CLOCK_MONOTONIC ns) and `_seq`.
