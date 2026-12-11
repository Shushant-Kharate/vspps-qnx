#include "vehicle_model.h"

#include <math.h>
#include <string.h>

#define CYCLE_LEN 120.0
#define MASS_KG   1800.0
#define PACK_KWH  75.0
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const double cycle[][2] = {
    {0, 0}, {10, 50}, {30, 50}, {40, 0}, {45, 0}, {60, 90}, {90, 90}, {100, 30}, {110, 30}, {120, 0}
};

static const char *const fault_names[] = { "none", "speed_spike", "tire_leak", "stale_steering" };

static double clampd(double x, double lo, double hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

double vm_cycle_speed(double t)
{
    t = fmod(t, CYCLE_LEN);
    size_t n = sizeof(cycle) / sizeof(cycle[0]);
    for (size_t i = 0; i + 1 < n; i++) {
        double t0 = cycle[i][0], v0 = cycle[i][1], t1 = cycle[i + 1][0], v1 = cycle[i + 1][1];
        if (t >= t0 && t <= t1) {
            return t1 > t0 ? v0 + (v1 - v0) * (t - t0) / (t1 - t0) : v1;
        }
    }
    return 0.0;
}

vm_fault_t vm_fault_from_name(const char *name)
{
    for (int i = 0; i < 4; i++) {
        if (strcmp(name, fault_names[i]) == 0) {
            return (vm_fault_t)i;
        }
    }
    return FAULT_NONE;
}

const char *vm_fault_name(vm_fault_t f)
{
    return (f >= FAULT_NONE && f <= FAULT_STALE_STEERING) ? fault_names[f] : "none";
}

void vm_init(vehicle_model_t *m)
{
    memset(m, 0, sizeof(*m));
    m->soc = 80.0;
    m->odo = 12000.0;
    m->cabin = 31.0;
    m->batt_temp = 28.0;
    m->tire_fl = 240.0;
    m->hvac_target = 21.0;
}

void vm_set_fault(vehicle_model_t *m, vm_fault_t f)
{
    m->fault = f;
    if (f == FAULT_SPEED_SPIKE) {
        m->spike_left = 0.095;   /* ~100 ms, so it is visible at any publish rate */
    }
    if (f != FAULT_TIRE_LEAK) {
        m->tire_fl = 240.0;
    }
}

#define OUT(id, v) do { m->out[id] = (v); m->has[id] = 1; } while (0)

void vm_step(vehicle_model_t *m, double dt)
{
    m->t += dt;
    double prev = m->speed;
    /* the car follows the target profile with a 1.5 s lag, so acceleration (and pedals, power) stay continuous */
    m->speed += (vm_cycle_speed(m->t) - m->speed) * (dt / 1.5);
    if (m->speed < 0.0) m->speed = 0.0;
    double accel = dt > 0 ? (m->speed - prev) / dt : 0.0;   /* km/h per s */
    double v = m->speed / 3.6, a = accel / 3.6;
    double p_kw = (MASS_KG * a * v + 0.5 * 1.2 * 0.6 * 2.3 * v * v * v + MASS_KG * 9.81 * 0.01 * v) / 1000.0 + 0.4;
    p_kw = clampd(p_kw, -150.0, 250.0);
    double volt = 340.0 + 0.6 * m->soc;
    double current = p_kw * 1000.0 / volt;
    volt -= 0.03 * current;
    m->soc = clampd(m->soc - p_kw * dt / 3600.0 / PACK_KWH * 100.0, 0.0, 100.0);
    m->odo += v * dt / 1000.0;
    m->cabin += (m->hvac_target - m->cabin) * dt / 60.0;
    m->batt_temp += ((25.0 + fabs(p_kw) * 0.08) - m->batt_temp) * dt / 120.0;
    /* driver demand is continuous in speed and acceleration; positive -> accelerator, negative -> brake */
    double demand = accel * 8.0 + m->speed * 0.15;
    double accel_pedal = clampd(demand, 0, 100);
    double brake = clampd(-demand * 1.2, 0, 100);
    double steer = 30.0 * sin(2 * M_PI * m->t / 17.0) * clampd((m->speed - 5.0) / 10.0, 0.0, 1.0);
    if (m->fault == FAULT_TIRE_LEAK) {
        m->tire_fl = m->tire_fl - 8.0 * dt > 0 ? m->tire_fl - 8.0 * dt : 0.0;
    }
    double speed_out = m->speed;
    if (m->spike_left > 0) {
        speed_out += 120.0;
        m->spike_left -= dt;
    }

    OUT(VSS_ID_VEHICLE_SPEED, speed_out);
    OUT(VSS_ID_VEHICLE_TRAVELED_DISTANCE, m->odo);
    OUT(VSS_ID_VEHICLE_POWERTRAIN_RANGE, m->soc / 100.0 * PACK_KWH / 0.16);
    OUT(VSS_ID_VEHICLE_POWERTRAIN_ELECTRIC_MOTOR_SPEED, (double)(long)(m->speed * 72.3));
    OUT(VSS_ID_VEHICLE_POWERTRAIN_ELECTRIC_MOTOR_POWER, p_kw);
    OUT(VSS_ID_VEHICLE_POWERTRAIN_TRACTION_BATTERY_CURRENT_VOLTAGE, volt);
    OUT(VSS_ID_VEHICLE_POWERTRAIN_TRACTION_BATTERY_CURRENT_CURRENT, current);
    OUT(VSS_ID_VEHICLE_POWERTRAIN_TRACTION_BATTERY_STATE_OF_CHARGE_CURRENT, m->soc);
    OUT(VSS_ID_VEHICLE_POWERTRAIN_TRACTION_BATTERY_TEMPERATURE_AVERAGE, m->batt_temp);
    OUT(VSS_ID_VEHICLE_POWERTRAIN_TRANSMISSION_SELECTED_GEAR, m->speed > 0.5 ? 1 : 0);
    OUT(VSS_ID_VEHICLE_CHASSIS_STEERING_WHEEL_ANGLE, round(steer));
    OUT(VSS_ID_VEHICLE_CHASSIS_ACCELERATOR_PEDAL_POSITION, round(accel_pedal));
    OUT(VSS_ID_VEHICLE_CHASSIS_BRAKE_PEDAL_POSITION, round(brake));
    OUT(VSS_ID_VEHICLE_CHASSIS_TIRES_FRONT_LEFT_PRESSURE, round(m->tire_fl));
    OUT(VSS_ID_VEHICLE_CHASSIS_TIRES_FRONT_RIGHT_PRESSURE, 241);
    OUT(VSS_ID_VEHICLE_CHASSIS_TIRES_REAR_LEFT_PRESSURE, 236);
    OUT(VSS_ID_VEHICLE_CHASSIS_TIRES_REAR_RIGHT_PRESSURE, 237);
    OUT(VSS_ID_VEHICLE_ADAS_ABS_IS_ENGAGED, brake > 60 ? 1 : 0);
    OUT(VSS_ID_VEHICLE_EXTERIOR_AIR_TEMPERATURE, 31.0);
    OUT(VSS_ID_VEHICLE_CABIN_HVAC_AMBIENT_AIR_TEMPERATURE, m->cabin);
}
