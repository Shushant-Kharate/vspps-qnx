/* Simulated EV drive cycle. Same equations as host/vspps/sim.py (VehicleModel). */
#ifndef VEHICLE_MODEL_H
#define VEHICLE_MODEL_H

#include "vss_signals.h"

typedef enum { FAULT_NONE = 0, FAULT_SPEED_SPIKE, FAULT_TIRE_LEAK, FAULT_STALE_STEERING } vm_fault_t;

typedef struct {
    double t, speed, soc, odo, cabin, batt_temp, tire_fl;
    double hvac_target;
    vm_fault_t fault;
    double spike_left;
    double out[VSS_SIGNAL_COUNT];   /* indexed by VSS_ID_*; booleans as 0/1 */
    int    has[VSS_SIGNAL_COUNT];   /* 1 if the model produces this signal */
} vehicle_model_t;

void vm_init(vehicle_model_t *m);
void vm_set_fault(vehicle_model_t *m, vm_fault_t f);
void vm_step(vehicle_model_t *m, double dt);
double vm_cycle_speed(double t);
vm_fault_t vm_fault_from_name(const char *name);
const char *vm_fault_name(vm_fault_t f);

#endif
