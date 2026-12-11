/* Host unit tests for the portable target code: ppsio, guard_core, vehicle_model.
 * Build/run on any host C compiler (see target/Makefile `make host-test`, or tools/check_c.py). */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "broker_core.h"
#include "gateway_core.h"
#include "guard_core.h"
#include "ppsio.h"
#include "vehicle_model.h"
#include "vss_signals.h"
#include "vss_policy.h"

static int g_fail, g_pass;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* --- ppsio ------------------------------------------------------------- */
typedef struct { int objs, attrs, dels, objdels; char last_obj[64], last_attr[64], last_enc[8], last_val[64]; } rec_t;

static void rec(void *ctx, pps_event_t ev, const char *obj, const char *attr, const char *enc, const char *value)
{
    rec_t *r = ctx;
    switch (ev) {
    case PPS_EV_OBJECT: r->objs++; snprintf(r->last_obj, sizeof(r->last_obj), "%s", obj); break;
    case PPS_EV_OBJECT_DEL: r->objdels++; break;
    case PPS_EV_ATTR_DEL: r->dels++; break;
    case PPS_EV_ATTR:
        r->attrs++;
        snprintf(r->last_attr, sizeof(r->last_attr), "%s", attr);
        snprintf(r->last_enc, sizeof(r->last_enc), "%s", enc);
        snprintf(r->last_val, sizeof(r->last_val), "%s", value);
        break;
    }
}

static void test_ppsio(void)
{
    char buf[] = "@Vehicle\nSpeed:n:42.5\nnote::a:b:c\n-Old\n+@Vehicle.Cabin\nIsOn:b:true\n-@Gone\n";
    rec_t r;
    memset(&r, 0, sizeof(r));
    CHECK(pps_parse(buf, rec, &r) == 3);
    CHECK(r.objs == 2 && r.dels == 1 && r.objdels == 1);
    CHECK(strcmp(r.last_obj, "Vehicle.Cabin") == 0);
    CHECK(strcmp(r.last_attr, "IsOn") == 0 && strcmp(r.last_enc, "b") == 0 && strcmp(r.last_val, "true") == 0);

    char colon[] = "@O\nnote::a:b:c\n";
    memset(&r, 0, sizeof(r));
    pps_parse(colon, rec, &r);
    CHECK(strcmp(r.last_val, "a:b:c") == 0 && strcmp(r.last_enc, "") == 0);

    char bad[] = "Speed:n:1\n";
    memset(&r, 0, sizeof(r));
    CHECK(pps_parse(bad, rec, &r) == -1);
    char bad2[] = "@O\nnocolons\n";
    CHECK(pps_parse(bad2, rec, &r) == -1);

    double v;
    int b;
    CHECK(pps_value_to_double("n", "12.25", &v, &b) == 0 && v == 12.25 && !b);
    CHECK(pps_value_to_double("b", "false", &v, &b) == 0 && v == 0.0 && b);
    CHECK(pps_value_to_double("n", "12x", &v, &b) == -1);
    CHECK(pps_value_to_double("", "12", &v, &b) == -1);

    char out[64];
    size_t len = 0;
    CHECK(pps_append_num(out, sizeof(out), &len, "Speed", 42.5, 0) == 0);
    CHECK(pps_append_num(out, sizeof(out), &len, "Rpm", 3615.4, 1) == 0);
    CHECK(pps_append_bool(out, sizeof(out), &len, "On", 1) == 0);
    CHECK(strcmp(out, "Speed:n:42.5\nRpm:n:3615\nOn:b:true\n") == 0);
    CHECK(pps_append_str(out, sizeof(out), &len, "x", "has\nnewline") == -1);
    size_t before = len;
    CHECK(pps_append_str(out, sizeof(out), &len, "long", "0123456789012345678901234567890123456789") == -1);
    CHECK(len == before && out[len] == '\0');
    CHECK(pps_append_num(out, sizeof(out), &len, "nan", NAN, 0) == -1);

    char esc[32];
    json_escape(esc, sizeof(esc), "a\"b\\c\n");
    CHECK(strcmp(esc, "a\\\"b\\\\c\\u000a") == 0);
}

/* --- guard ------------------------------------------------------------- */
static int g_alerts[5], g_speed_stale, g_verbose;
static void on_alert(void *ctx, alert_kind_t k, const char *path, const char *msg)
{
    (void)ctx;
    g_alerts[k]++;
    if (k == AL_STALE && strcmp(path, "Vehicle.Speed") == 0) g_speed_stale++;
    if (g_verbose) printf("  alert %s %s: %s\n", guard_kind_name(k), path, msg);
}

static void test_guard(void)
{
    guard_t g;
    memset(g_alerts, 0, sizeof(g_alerts));
    guard_init(&g, on_alert, NULL);
    const uint64_t s = 1000000000ull;
    guard_update(&g, "Vehicle", "Speed", "n", "50", 10 * s);
    guard_update(&g, "Vehicle", "Speed", "n", "50.5", 10 * s + 20000000ull);   /* 25 km/h/s: ok */
    CHECK(g.alerts == 0);
    guard_update(&g, "Vehicle", "Speed", "n", "170", 10 * s + 40000000ull);    /* spike */
    CHECK(g_alerts[AL_RATE] == 1);
    guard_update(&g, "Vehicle", "Speed", "n", "300", 20 * s);                  /* > max 250 */
    CHECK(g_alerts[AL_RANGE] == 1);
    guard_update(&g, "Vehicle", "Speed", "b", "true", 20 * s);
    CHECK(g_alerts[AL_TYPE] == 1);
    guard_update(&g, "Vehicle", "Bogus", "n", "1", 20 * s);
    CHECK(g_alerts[AL_UNKNOWN] == 1);
    guard_update(&g, "Vehicle", "_ts", "n", "1", 20 * s);                      /* metadata ignored */
    guard_update(&g, "VSPPS.Feeder", "x", "n", "1", 20 * s);
    CHECK(g_alerts[AL_UNKNOWN] == 1);
    guard_update(&g, "Vehicle.ADAS.ABS", "IsEngaged", "b", "false", 20 * s);
    CHECK(g_alerts[AL_TYPE] == 1);

    /* staleness: Speed is 50 Hz -> 60 ms, floored at 250 ms */
    guard_check_stale(&g, 20 * s + 200000000ull);
    CHECK(g_alerts[AL_STALE] == 0);
    guard_check_stale(&g, 20 * s + 300000000ull);
    CHECK(g_speed_stale == 1);
    guard_check_stale(&g, 20 * s + 400000000ull);   /* reported once only */
    CHECK(g_speed_stale == 1);
    guard_update(&g, "Vehicle", "Speed", "n", "100", 20 * s + 500000000ull);  /* fresh again */
    CHECK(g.stale_reported[VSS_ID_VEHICLE_SPEED] == 0);
}

/* --- vehicle model ------------------------------------------------------ */
static void test_model(void)
{
    CHECK(fabs(vm_cycle_speed(5) - 25.0) < 1e-9);
    CHECK(fabs(vm_cycle_speed(70) - 90.0) < 1e-9);
    CHECK(fabs(vm_cycle_speed(125) - 25.0) < 1e-9);

    vehicle_model_t m;
    vm_init(&m);
    guard_t g;
    memset(g_alerts, 0, sizeof(g_alerts));
    guard_init(&g, on_alert, NULL);
    g_verbose = 1;
    /* run 2 full cycles at 100 Hz, feeding every numeric signal to the guard: a healthy vehicle must raise nothing */
    for (int k = 1; k <= 24000; k++) {
        vm_step(&m, 0.01);
        uint64_t t = (uint64_t)k * 10000000ull;
        for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
            if (!m.has[i]) continue;
            const vss_signal_t *s = &vss_signals[i];
            int div = s->rate_hz > 0 ? (int)(100 / s->rate_hz + 0.5) : 1;
            if (k % div) continue;
            char val[32];
            if (s->type == VSS_T_BOOL) snprintf(val, sizeof(val), "%s", m.out[i] != 0 ? "true" : "false");
            else snprintf(val, sizeof(val), "%.6g", m.out[i]);
            guard_update(&g, s->obj, s->attr, s->type == VSS_T_BOOL ? "b" : "n", val, t);
        }
    }
    g_verbose = 0;
    CHECK(g.alerts == 0);
    if (g.alerts) {
        printf("  healthy run alerts: range=%d rate=%d type=%d\n", g_alerts[0], g_alerts[1], g_alerts[3]);
    }
    CHECK(m.soc < 80.0 && m.soc > 70.0);

    vm_set_fault(&m, FAULT_TIRE_LEAK);
    for (int k = 0; k < 1500; k++) vm_step(&m, 0.01);
    CHECK(m.out[VSS_ID_VEHICLE_CHASSIS_TIRES_FRONT_LEFT_PRESSURE] < 150);

    vm_set_fault(&m, FAULT_SPEED_SPIKE);
    vm_step(&m, 0.01);
    CHECK(m.out[VSS_ID_VEHICLE_SPEED] - m.speed > 100);
    for (int k = 0; k < 10; k++) vm_step(&m, 0.01);
    CHECK(fabs(m.out[VSS_ID_VEHICLE_SPEED] - m.speed) < 1e-9);
    CHECK(vm_fault_from_name("stale_steering") == FAULT_STALE_STEERING);
    CHECK(strcmp(vm_fault_name(FAULT_TIRE_LEAK), "tire_leak") == 0);
}

/* --- PPS delta mode ---------------------------------------------------- */
/* Feed the guard the way vss_guard sees a real `.all?wait,delta` stream: per object block, only the
 * attributes whose text changed, plus _ts. Returns the number of alerts. */
static unsigned long run_delta(int use_touch, int seconds, int stale_steering)
{
    vehicle_model_t m;
    vm_init(&m);
    guard_t g;
    memset(g_alerts, 0, sizeof(g_alerts));
    guard_init(&g, on_alert, NULL);
    static char last[VSS_SIGNAL_COUNT][32];
    memset(last, 0, sizeof(last));
    for (int k = 1; k <= seconds * 100; k++) {
        vm_step(&m, 0.01);
        uint64_t t = (uint64_t)k * 10000000ull;
        for (int o = 0; o < VSS_OBJECT_COUNT; o++) {
            if (stale_steering && k > 1000 && strcmp(   /* steering goes silent after 10 s */vss_objects[o], "Vehicle.Chassis.SteeringWheel") == 0) continue;
            double rate = 0;
            for (int i = 0; i < VSS_SIGNAL_COUNT; i++)
                if (vss_signals[i].kind == VSS_SENSOR && strcmp(vss_signals[i].obj, vss_objects[o]) == 0 &&
                    vss_signals[i].rate_hz > rate) rate = vss_signals[i].rate_hz;
            if (rate <= 0 || k % (int)(100 / rate + 0.5)) continue;
            for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
                const vss_signal_t *s = &vss_signals[i];
                if (!m.has[i] || s->kind != VSS_SENSOR || strcmp(s->obj, vss_objects[o]) != 0) continue;
                char val[32];
                size_t len = 0;
                if (s->type == VSS_T_BOOL) pps_append_bool(val, sizeof(val), &len, "x", m.out[i] != 0);
                else pps_append_num(val, sizeof(val), &len, "x", m.out[i], s->type == VSS_T_INT);
                if (strcmp(val, last[i]) == 0) continue;            /* unchanged: not in the delta */
                snprintf(last[i], sizeof(last[i]), "%s", val);
                val[strlen(val) - 1] = '\0';                          /* "x:n:12.5" -> value after 2nd ':' */
                char *v = strchr(strchr(val, ':') + 1, ':') + 1;
                guard_update(&g, s->obj, s->attr, s->type == VSS_T_BOOL ? "b" : "n", v, t);
            }
            if (use_touch) guard_touch_object(&g, vss_objects[o], t);
        }
        if (k % 5 == 0) guard_check_stale(&g, t);                     /* supervisor at 20 Hz */
    }
    return g.alerts;
}

static void test_delta_mode(void)
{
    /* regression: without the heartbeat, steady sensors (tyres, outside air, a parked car) go STALE */
    CHECK(run_delta(0, 60, 0) > 0 && g_alerts[AL_STALE] > 0);
    /* with the heartbeat a healthy 2-cycle drive is silent */
    CHECK(run_delta(1, 240, 0) == 0);
    /* a really silent object is still caught, and only that one */
    run_delta(1, 30, 1);
    CHECK(g_alerts[AL_STALE] == 1 && g_alerts[AL_RANGE] == 0 && g_alerts[AL_RATE] == 0);

    /* touch must refresh last_t so a later change is rated over the right interval */
    guard_t g;
    memset(g_alerts, 0, sizeof(g_alerts));
    guard_init(&g, on_alert, NULL);
    const uint64_t s = 1000000000ull;
    guard_update(&g, "Vehicle", "Speed", "n", "0", 1 * s);
    guard_touch_object(&g, "Vehicle", 5 * s);                          /* still 0 at t=5 s */
    CHECK(g.last_t[VSS_ID_VEHICLE_SPEED] == 5 * s);
    guard_update(&g, "Vehicle", "Speed", "n", "30", 6 * s);            /* 30 km/h in 1 s: ok (limit 40) */
    CHECK(g.alerts == 0);
    guard_update(&g, "Vehicle", "Speed", "n", "100", 7 * s);           /* 70 km/h in 1 s: RATE */
    CHECK(g_alerts[AL_RATE] == 1);
    /* touching an object never invents values for sensors it has not seen */
    guard_touch_object(&g, "Vehicle.Exterior", 8 * s);
    CHECK(g.have[VSS_ID_VEHICLE_EXTERIOR_AIR_TEMPERATURE] == 0);
    /* touch re-arms STALE reporting */
    guard_check_stale(&g, 9 * s);
    CHECK(g_alerts[AL_STALE] >= 1 && g.stale_reported[VSS_ID_VEHICLE_SPEED] == 1);
    guard_touch_object(&g, "Vehicle", 9 * s + 1);
    CHECK(g.stale_reported[VSS_ID_VEHICLE_SPEED] == 0);

    /* a restarted publisher (_seq not increasing) is a new session: no RATE across the restart */
    memset(g_alerts, 0, sizeof(g_alerts));
    guard_init(&g, on_alert, NULL);
    CHECK(guard_object_seq(&g, "Vehicle.Cabin.HVAC", 500) == 0);
    guard_update(&g, "Vehicle.Cabin.HVAC", "AmbientAirTemperature", "n", "24", 10 * s);
    CHECK(guard_object_seq(&g, "Vehicle.Cabin.HVAC", 501) == 0);
    guard_update(&g, "Vehicle.Cabin.HVAC", "AmbientAirTemperature", "n", "24.1", 11 * s);
    CHECK(guard_object_seq(&g, "Vehicle.Cabin.HVAC", 3) == 1);       /* feeder restarted */
    guard_update(&g, "Vehicle.Cabin.HVAC", "AmbientAirTemperature", "n", "31", 12 * s);   /* model reset */
    CHECK(g_alerts[AL_RATE] == 0);
    CHECK(guard_object_seq(&g, "Vehicle.Cabin.HVAC", 4) == 0);
    guard_update(&g, "Vehicle.Cabin.HVAC", "AmbientAirTemperature", "n", "40", 13 * s);   /* 9 C/s in-session: RATE */
    CHECK(g_alerts[AL_RATE] == 1);
    /* range is still checked on the first value after a restart */
    CHECK(guard_object_seq(&g, "Vehicle.Cabin.HVAC", 1) == 1);
    guard_update(&g, "Vehicle.Cabin.HVAC", "AmbientAirTemperature", "n", "99", 14 * s);
    CHECK(g_alerts[AL_RANGE] == 1 && g_alerts[AL_RATE] == 1);
}

/* --- gateway write policy ------------------------------------------------ */
static void test_gateway(void)
{
    const vss_signal_t *s = NULL;
    char line[128], f[32], out[64];
    int is_str;

    CHECK(gw_json_field("{\"path\": \"A.B\", \"value\" : 22.5}", "value", out, sizeof(out), &is_str) == 0 &&
          !is_str && strcmp(out, "22.5") == 0);
    CHECK(gw_json_field("{\"path\":\"A.B\"}", "path", out, sizeof(out), &is_str) == 0 && is_str &&
          strcmp(out, "A.B") == 0);
    CHECK(gw_json_field("{\"path\":\"unterminated}", "path", out, sizeof(out), &is_str) == -1);
    CHECK(gw_json_field("{\"value\":}", "value", out, sizeof(out), &is_str) == -1);
    CHECK(gw_json_field("{}", "value", out, sizeof(out), &is_str) == -1);
    char tiny[4];
    CHECK(gw_json_field("{\"path\":\"Vehicle.Speed\"}", "path", tiny, sizeof(tiny), &is_str) == -1);  /* too long */

    const char *hvac = "{\"path\":\"Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature\",\"value\":22}";
    CHECK(gw_validate_set(hvac, &s, line, sizeof(line)) == NULL && strcmp(line, "Temperature:n:22\n") == 0 &&
          strcmp(s->obj, "Vehicle.Cabin.HVAC.Station.Row1.Driver") == 0);
    CHECK(strcmp(gw_validate_set("{\"path\":\"Vehicle.Speed\",\"value\":10}", &s, line, sizeof(line)),
                 "only actuators are writable") == 0);
    CHECK(strcmp(gw_validate_set("{\"path\":\"Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature\",\"value\":99}",
                                 &s, line, sizeof(line)), "out of range") == 0);
    CHECK(strcmp(gw_validate_set("{\"path\":\"Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature\",\"value\":nan}",
                                 &s, line, sizeof(line)), "expected number") == 0);   /* bug found in QA */
    CHECK(strcmp(gw_validate_set("{\"path\":\"Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature\",\"value\":1e999}",
                                 &s, line, sizeof(line)), "expected number") == 0);
    CHECK(strcmp(gw_validate_set("{\"path\":\"Vehicle.Cabin.HVAC.Station.Row1.Driver.Temperature\",\"value\":\"22\"}",
                                 &s, line, sizeof(line)), "expected number") == 0);
    CHECK(gw_validate_set("{\"path\":\"Vehicle.Body.Lights.Beam.Low.IsOn\",\"value\":true}", &s, line, sizeof(line)) == NULL &&
          strcmp(line, "IsOn:b:true\n") == 0);
    CHECK(strcmp(gw_validate_set("{\"path\":\"Vehicle.Body.Lights.Beam.Low.IsOn\",\"value\":1}", &s, line, sizeof(line)),
                 "expected boolean") == 0);
    CHECK(strcmp(gw_validate_set("{\"path\":\"Vehicle.Nope\",\"value\":1}", &s, line, sizeof(line)), "unknown signal") == 0);
    CHECK(strcmp(gw_validate_set("{\"value\":1}", &s, line, sizeof(line)), "need path and value") == 0);

    CHECK(gw_validate_fault("{\"fault\":\"tire_leak\"}", f, sizeof(f)) == 0 && strcmp(f, "tire_leak") == 0);
    CHECK(gw_validate_fault("{\"fault\":\"bogus\"}", f, sizeof(f)) == -1);
    CHECK(gw_validate_fault("{\"fault\":3}", f, sizeof(f)) == -1);

    gw_render_value(out, sizeof(out), "", "say \"hi\"");
    CHECK(strcmp(out, "\"say \\\"hi\\\"\"") == 0);
    gw_render_value(out, sizeof(out), "b", "true");
    CHECK(strcmp(out, "true") == 0);
}

static void test_ppsio_edges(void)
{
    rec_t r;
    memset(&r, 0, sizeof(r));
    char trunc[] = "#@Vehicle\nSpeed:n:1";            /* truncated object marker, no final newline */
    CHECK(pps_parse(trunc, rec, &r) == 1 && strcmp(r.last_val, "1") == 0);
    char empty[] = "";
    CHECK(pps_parse(empty, rec, &r) == 0);
    char only_ts[] = "@Vehicle.Chassis.Tires\n_seq:n:7\n_ts:n:123\n";   /* a delta block with nothing changed */
    memset(&r, 0, sizeof(r));
    CHECK(pps_parse(only_ts, rec, &r) == 2 && r.objs == 1);
    char noattr[] = "@O\n:n:1\n";                    /* empty attribute name */
    CHECK(pps_parse(noattr, rec, &r) == -1);
}

/* broker_core: the portable half of vsbrokerd */
static broker_t g_bk;   /* large: keep it off the stack */

static void test_broker(void)
{
    broker_t *b = &g_bk;
    bk_init(b);
    char path[64] = "vss/.all?wait,delta,nopersist,f=x";
    bk_opts_t o;
    bk_split_opts(path, &o);
    CHECK(strcmp(path, "vss/.all") == 0 && o.wait && o.delta && o.nopersist);
    char p2[16] = "vss/Obj";
    bk_split_opts(p2, &o);
    CHECK(!o.wait && !o.delta && strcmp(p2, "vss/Obj") == 0);

    int err;
    CHECK(bk_create(b, "vss/Obj", &err) == NULL && err == ENOENT);      /* no directory yet */
    CHECK(bk_mkdir(b, "vss") == 0 && bk_mkdir(b, "vss") == EEXIST);
    CHECK(bk_mkdir(b, "a/b") == ENOENT && bk_mkdir(b, "vss/.hidden") == EINVAL);
    CHECK(bk_create(b, "vss/bad@name", &err) == NULL && err == EINVAL);
    bk_obj_t *x = bk_create(b, "vss/Obj", &err);
    bk_obj_t *y = bk_create(b, "vss/Other", &err);
    CHECK(x && y && bk_create(b, "vss/Obj", &err) == x);

    char out[1024];
    const char *w1 = "@Obj\nSpeed:n:42\nGear:s:D\n";
    CHECK(bk_write(b, x, w1, strlen(w1)) == 0);
    CHECK(bk_render_full(x, out, sizeof(out)) > 0 && strcmp(out, "@Obj\nSpeed:n:42\nGear:s:D\n") == 0);
    CHECK(bk_render_full(x, out, 8) == 0);                               /* does not fit */

    /* all-or-nothing writes */
    const char *bad = "Speed:n:1\nnocolon\n";
    CHECK(bk_write(b, x, bad, strlen(bad)) == EINVAL);
    const char *bad2 = "9lives:n:1\n";
    CHECK(bk_write(b, x, bad2, strlen(bad2)) == EINVAL);
    bk_render_full(x, out, sizeof(out));
    CHECK(strstr(out, "Speed:n:42") != NULL);

    /* delta per subscriber */
    uint64_t since = 0;
    CHECK(bk_render_delta(x, since, out, sizeof(out)) > 0 && strstr(out, "Gear:s:D"));
    since = x->gen;
    CHECK(bk_write(b, x, "Speed:n:42\n", 11) == 0);                     /* same value */
    CHECK(bk_render_delta(x, since, out, sizeof(out)) == 0 && x->gen == since);
    CHECK(bk_write(b, x, "Speed:n:43\r\n", 12) == 0);                   /* CRLF tolerated */
    CHECK(bk_render_delta(x, since, out, sizeof(out)) > 0 && strcmp(out, "@Obj\nSpeed:n:43\n") == 0);
    since = x->gen;
    CHECK(bk_write(b, x, "-Gear\n", 6) == 0);
    CHECK(bk_render_delta(x, since, out, sizeof(out)) > 0 && strcmp(out, "@Obj\n-Gear\n") == 0);
    CHECK(bk_render_delta(x, 0, out, sizeof(out)) > 0 && !strstr(out, "Gear"));   /* fresh reader */

    /* .all: per-object tracking, two independent subscribers */
    static uint64_t s1[BK_MAX_OBJS], s2[BK_MAX_OBJS];
    CHECK(bk_write(b, y, "On:b:true\n", 10) == 0);
    CHECK(bk_dir_has_changes(b, "vss", s1));
    CHECK(bk_render_dir_delta(b, "vss", s1, out, sizeof(out)) > 0 && strstr(out, "@Obj") && strstr(out, "@Other"));
    CHECK(!bk_dir_has_changes(b, "vss", s1) && bk_dir_has_changes(b, "vss", s2));
    CHECK(bk_write(b, y, "On:b:false\n", 11) == 0);
    CHECK(bk_render_dir_delta(b, "vss", s1, out, sizeof(out)) > 0 && strcmp(out, "@Other\nOn:b:false\n") == 0);
    CHECK(bk_render_dir_delta(b, "vss", s2, out, sizeof(out)) > 0 && strstr(out, "@Obj"));
    /* a small buffer leaves objects pending for the next read */
    CHECK(bk_write(b, x, "Speed:n:44\n", 11) == 0 && bk_write(b, y, "On:b:true\n", 10) == 0);
    CHECK(bk_render_dir_delta(b, "vss", s1, out, 24) > 0 && bk_dir_has_changes(b, "vss", s1));
    CHECK(bk_render_dir_delta(b, "vss", s1, out, sizeof(out)) > 0 && !bk_dir_has_changes(b, "vss", s1));

    /* deletion and listing */
    char name[BK_NAME_MAX];
    int is_dir, n = 0;
    while (bk_list(b, "vss", n, name, sizeof(name), &is_dir)) n++;
    CHECK(n == 2);
    CHECK(bk_unlink(b, y) == 0 && bk_find(b, "vss/Other") == NULL);
    CHECK(bk_render_dir_delta(b, "vss", s1, out, sizeof(out)) > 0 && strcmp(out, "-@Other\n") == 0);
    CHECK(bk_list(b, "vss", 1, name, sizeof(name), &is_dir) == 0);
    CHECK(bk_list(b, "", 0, name, sizeof(name), &is_dir) == 1 && is_dir && strcmp(name, "vss") == 0);
    bk_obj_t *y2 = bk_create(b, "vss/Other", &err);                    /* revived */
    CHECK(y2 == y && y2->n == 0);
}

/* --- strict mode: broker write policy from the VSS table ----------------- */
static int strict_cb(void *ctx, const bk_obj_t *o, const char *attr, const char *enc, const char *val)
{
    char why[160];
    if (strcmp(o->dir, "vss") != 0) return 0;
    int rc = vss_policy_check(o->name, attr, enc, val, why, sizeof(why));
    if (rc && ctx) snprintf((char *)ctx, 160, "%s", why);
    return rc;
}

static void test_strict(void)
{
    char why[160];
    CHECK(vss_policy_check("Vehicle", "Speed", "n", "120", why, sizeof(why)) == 0);
    CHECK(vss_policy_check("Vehicle", "Speed", "n", "400", why, sizeof(why)) == EINVAL && strstr(why, "outside 0..250"));
    CHECK(vss_policy_check("Vehicle", "Speed", "n", "-1", why, sizeof(why)) == EINVAL);
    CHECK(vss_policy_check("Vehicle", "Speed", "n", "nan", why, sizeof(why)) == EINVAL);
    CHECK(vss_policy_check("Vehicle", "Speed", "", "fast", why, sizeof(why)) == EINVAL);
    CHECK(vss_policy_check("Vehicle", "Sped", "n", "1", why, sizeof(why)) == EINVAL && strstr(why, "not in the VSS spec"));
    CHECK(vss_policy_check("Vehicle.Powertrain.Transmission", "SelectedGear", "n", "0.5", why, sizeof(why)) == EINVAL);
    CHECK(vss_policy_check("Vehicle.Powertrain.Transmission", "SelectedGear", "n", "-1", why, sizeof(why)) == 0);
    CHECK(vss_policy_check("Vehicle.ADAS.ABS", "IsEngaged", "b", "true", why, sizeof(why)) == 0);
    CHECK(vss_policy_check("Vehicle.ADAS.ABS", "IsEngaged", "n", "1", why, sizeof(why)) == EINVAL);
    CHECK(vss_policy_check("Vehicle.VehicleIdentification", "VIN", "", "ABC", why, sizeof(why)) == 0);
    CHECK(vss_policy_check("Vehicle", "_ts", "n", "123", why, sizeof(why)) == 0);
    CHECK(vss_policy_check("VSPPS.Control", "fault", "", "tire_leak", why, sizeof(why)) == 0);

    /* in the broker: a refused line refuses the whole write, other directories are not checked */
    broker_t *b = &g_bk;
    bk_init(b);
    char reason[160] = "";
    b->check = strict_cb;
    b->check_ctx = reason;
    int err;
    CHECK(bk_mkdir(b, "vss") == 0 && bk_mkdir(b, "other") == 0);
    bk_obj_t *v = bk_create(b, "vss/Vehicle", &err);
    bk_obj_t *z = bk_create(b, "other/Vehicle", &err);
    CHECK(v && z && bk_write(b, v, "Speed:n:50\n_seq:n:1\n", 20) == 0);
    uint64_t gen = b->gen;
    const char *w = "Speed:n:51\nTraveledDistance:n:9\nSpeed:n:400\n";
    CHECK(bk_write(b, v, w, strlen(w)) == EINVAL && b->gen == gen && strstr(reason, "Vehicle.Speed"));
    char out[256];
    CHECK(bk_render_full(v, out, sizeof(out)) > 0 && strstr(out, "Speed:n:50") && !strstr(out, "TraveledDistance"));
    CHECK(bk_write(b, z, "Speed:n:400\n", 12) == 0);                     /* outside the strict dir */
}
int main(void)
{
    test_ppsio();
    test_ppsio_edges();
    test_gateway();
    test_guard();
    test_model();
    test_delta_mode();
    test_broker();
    test_strict();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
