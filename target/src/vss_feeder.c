/*
 * vss_feeder - simulated vehicle that publishes COVESA VSS signals into QNX PPS.
 *
 *  - one PPS object per VSS branch under the root (default /pps/vss), see generated/PPS_LAYOUT.md
 *  - a SCHED_FIFO loop woken by a timer pulse (rt_qnx.c) at --tick Hz; each object is
 *    published at the rate declared in the VSS spec (x-vspps-rate-hz)
 *  - every write carries _ts (CLOCK_MONOTONIC ns) and _seq so subscribers can measure latency
 *  - subscribes (?delta) to the HVAC actuator and VSPPS.Control (fault injection)
 *  - publishes its own timing statistics to VSPPS.Feeder once per second
 *
 * usage: vss_feeder [-r root] [-p priority] [-t tick_hz] [-v]
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ppsio.h"
#include "rt.h"
#include "vehicle_model.h"
#include "vss_signals.h"

#define MAX_PATH   256
#define BUF_SZ     2048
#define JIT_BUCKETS 20000   /* 1 us buckets */

static volatile sig_atomic_t g_stop;
static unsigned long g_hist[JIT_BUCKETS + 1];

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static int open_obj(const char *root, const char *obj, const char *opts, int flags)
{
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s/%s%s", root, obj, opts ? opts : "");
    int fd = open(path, flags, 0666);
    if (fd == -1) {
        fprintf(stderr, "vss_feeder: open %s: %s\n", path, strerror(errno));
    }
    return fd;
}

/* Write default values for attributes/actuators that are not present yet (PPS persists them). */
static void publish_defaults(const char *root)
{
    for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
        const vss_signal_t *s = &vss_signals[i];
        if (!s->def) {
            continue;
        }
        char buf[BUF_SZ];
        int fd = open_obj(root, s->obj, NULL, O_RDWR | O_CREAT);
        if (fd == -1) {
            continue;
        }
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        buf[n > 0 ? n : 0] = '\0';
        char needle[96];
        snprintf(needle, sizeof(needle), "\n%s:", s->attr);
        if (!strstr(buf, needle)) {
            size_t len = 0;
            char out[256];
            if (s->type == VSS_T_STRING) {
                pps_append_str(out, sizeof(out), &len, s->attr, s->def);
            } else if (s->type == VSS_T_BOOL) {
                pps_append_bool(out, sizeof(out), &len, s->attr, strcmp(s->def, "true") == 0);
            } else {
                pps_append_num(out, sizeof(out), &len, s->attr, atof(s->def), s->type == VSS_T_INT);
            }
            if (write(fd, out, len) != (ssize_t)len) {
                fprintf(stderr, "vss_feeder: default for %s: %s\n", s->path, strerror(errno));
            }
        }
        close(fd);
    }
}

typedef struct {
    vehicle_model_t *m;
} ctl_ctx_t;

static void on_ctl(void *ctx, pps_event_t ev, const char *obj, const char *attr, const char *enc, const char *value)
{
    ctl_ctx_t *c = ctx;
    if (ev != PPS_EV_ATTR) {
        return;
    }
    if (strcmp(obj, "VSPPS.Control") == 0 && strcmp(attr, "fault") == 0) {
        vm_fault_t f = vm_fault_from_name(value);
        if (f != c->m->fault) {
            printf("vss_feeder: fault injection -> %s\n", vm_fault_name(f));
            vm_set_fault(c->m, f);
        }
    } else if (strcmp(attr, "Temperature") == 0) {
        double v;
        int is_bool;
        if (pps_value_to_double(enc, value, &v, &is_bool) == 0 && !is_bool) {
            c->m->hvac_target = v;
        }
    }
}

static void drain(int fd, ctl_ctx_t *ctx)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };
    while (poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
        char buf[BUF_SZ];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n <= 0) {
            break;
        }
        buf[n] = '\0';
        pps_parse(buf, on_ctl, ctx);
    }
}

static unsigned long hist_pct(double pct, unsigned long total)
{
    unsigned long want = (unsigned long)(pct / 100.0 * (double)total), acc = 0;
    for (int i = 0; i <= JIT_BUCKETS; i++) {
        acc += g_hist[i];
        if (acc > want) {
            return (unsigned long)i;
        }
    }
    return JIT_BUCKETS;
}

int main(int argc, char **argv)
{
    const char *root = "/pps/vss";
    int prio = 40, tick_hz = 100, verbose = 0, opt;

    while ((opt = getopt(argc, argv, "r:p:t:v")) != -1) {
        switch (opt) {
        case 'r': root = optarg; break;
        case 'p': prio = atoi(optarg); break;
        case 't': tick_hz = atoi(optarg); break;
        case 'v': verbose = 1; break;
        default:
            fprintf(stderr, "usage: %s [-r root] [-p prio] [-t tick_hz] [-v]\n", argv[0]);
            return 1;
        }
    }
    if (tick_hz < 1 || tick_hz > 2000) {
        fprintf(stderr, "vss_feeder: tick must be 1..2000 Hz\n");
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (mkdir(root, 0777) == -1 && errno != EEXIST) {
        fprintf(stderr, "vss_feeder: mkdir %s: %s (is the pps server running?)\n", root, strerror(errno));
        return 1;
    }

    /* objects: one fd per VSS branch that carries periodic sensors */
    int obj_fd[VSS_OBJECT_COUNT];
    int obj_div[VSS_OBJECT_COUNT];
    for (int o = 0; o < VSS_OBJECT_COUNT; o++) {
        double rate = 0;
        for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
            if (vss_signals[i].kind == VSS_SENSOR && strcmp(vss_signals[i].obj, vss_objects[o]) == 0 &&
                vss_signals[i].rate_hz > rate) {
                rate = vss_signals[i].rate_hz;
            }
        }
        obj_div[o] = rate > 0 ? (int)(tick_hz / rate + 0.5) : 0;
        if (obj_div[o] == 0 && rate > 0) {
            obj_div[o] = 1;
        }
        /* Sensor values are live data: ask PPS not to persist them across a restart (?nopersist),
         * so nobody reads last boot's speed as current. Fall back to a plain open if refused. */
        obj_fd[o] = -1;
        if (obj_div[o]) {
            char p[MAX_PATH];
            snprintf(p, sizeof(p), "%s/%s?nopersist", root, vss_objects[o]);
            obj_fd[o] = open(p, O_WRONLY | O_CREAT, 0666);
            if (obj_fd[o] == -1) {
                obj_fd[o] = open_obj(root, vss_objects[o], NULL, O_WRONLY | O_CREAT);
            }
        }
        if (obj_div[o] && obj_fd[o] == -1) {
            return 1;
        }
    }
    publish_defaults(root);

    int stats_fd = open_obj(root, "VSPPS.Feeder", NULL, O_WRONLY | O_CREAT);
    /* Always start healthy: a fault left in VSPPS.Control by an earlier run (PPS persists objects)
     * must not silently come back after a restart. */
    int ctl_w = open_obj(root, "VSPPS.Control", NULL, O_WRONLY | O_CREAT);
    if (ctl_w != -1) {
        if (write(ctl_w, "fault::none\n", 12) != 12) {
            perror("vss_feeder: init VSPPS.Control");
        }
        close(ctl_w);
    }
    int ctl_fd = open_obj(root, "VSPPS.Control", "?delta", O_RDONLY | O_NONBLOCK);
    int hvac_fd = open_obj(root, "Vehicle.Cabin.HVAC.Station.Row1.Driver", "?delta", O_RDONLY | O_NONBLOCK);

    vehicle_model_t model;
    vm_init(&model);
    ctl_ctx_t cctx = { &model };

    if (rt_set_priority(prio) != 0) {
        fprintf(stderr, "vss_feeder: continuing at default priority\n");
        prio = 0;
    }
    const uint64_t period_ns = 1000000000ull / (uint64_t)tick_hz;
    rt_timer_t *tm = rt_timer_create(period_ns, prio);
    if (!tm) {
        return 1;
    }
    printf("vss_feeder: %d signals, %d objects under %s, tick %d Hz, SCHED_FIFO prio %d\n",
           VSS_SIGNAL_COUNT, VSS_OBJECT_COUNT, root, tick_hz, prio);
    printf("vss_feeder: timing via %s\n", rt_platform());
    fflush(stdout);

    const double cps = (double)rt_cycles_per_sec();
    uint64_t last_cyc = 0, total = 0, overruns = 0, seq = 0;
    unsigned long jmax = 0, win_max = 0;
    uint64_t next_stats = rt_now_ns() + 1000000000ull;
    unsigned long tick = 0;

    while (!g_stop) {
        if (rt_timer_wait(tm) != 0) {
            break;
        }
        uint64_t cyc = rt_cycles();
        if (last_cyc) {
            double interval_us = (double)(cyc - last_cyc) * 1e6 / cps;
            double dev = interval_us - (double)period_ns / 1000.0;
            unsigned long j = (unsigned long)(dev < 0 ? -dev : dev);
            g_hist[j > JIT_BUCKETS ? JIT_BUCKETS : j]++;
            total++;
            if (j > jmax) jmax = j;
            if (j > win_max) win_max = j;
            if (interval_us > 2.0 * (double)period_ns / 1000.0) overruns++;
        }
        last_cyc = cyc;
        tick++;

        if (ctl_fd != -1) drain(ctl_fd, &cctx);
        if (hvac_fd != -1) drain(hvac_fd, &cctx);

        vm_step(&model, (double)period_ns / 1e9);

        for (int o = 0; o < VSS_OBJECT_COUNT; o++) {
            if (!obj_div[o] || tick % (unsigned long)obj_div[o] != 0) {
                continue;
            }
            if (model.fault == FAULT_STALE_STEERING && strcmp(vss_objects[o], "Vehicle.Chassis.SteeringWheel") == 0) {
                continue;
            }
            char buf[BUF_SZ];
            size_t len = 0;
            for (int i = 0; i < VSS_SIGNAL_COUNT; i++) {
                const vss_signal_t *s = &vss_signals[i];
                if (!model.has[i] || s->kind != VSS_SENSOR || strcmp(s->obj, vss_objects[o]) != 0) {
                    continue;
                }
                if (s->type == VSS_T_BOOL) {
                    pps_append_bool(buf, sizeof(buf), &len, s->attr, model.out[i] != 0.0);
                } else {
                    pps_append_num(buf, sizeof(buf), &len, s->attr, model.out[i], s->type == VSS_T_INT);
                }
            }
            if (len == 0) {
                continue;
            }
            pps_append_i64(buf, sizeof(buf), &len, "_seq", (long long)++seq);
            pps_append_i64(buf, sizeof(buf), &len, "_ts", (long long)rt_now_ns());  /* last: closest to write() */
            if (write(obj_fd[o], buf, len) != (ssize_t)len) {
                fprintf(stderr, "vss_feeder: write %s: %s\n", vss_objects[o], strerror(errno));
            }
        }

        uint64_t now = rt_now_ns();
        if (now >= next_stats) {
            next_stats += 1000000000ull;
            char buf[512];
            size_t len = 0;
            pps_append_i64(buf, sizeof(buf), &len, "period_us", (long long)(period_ns / 1000));
            pps_append_i64(buf, sizeof(buf), &len, "priority", prio);
            pps_append_i64(buf, sizeof(buf), &len, "ticks", (long long)total);
            pps_append_i64(buf, sizeof(buf), &len, "jitter_max_us", (long long)jmax);
            pps_append_i64(buf, sizeof(buf), &len, "jitter_p99_us", (long long)hist_pct(99.0, (unsigned long)total));
            pps_append_i64(buf, sizeof(buf), &len, "jitter_p50_us", (long long)hist_pct(50.0, (unsigned long)total));
            pps_append_i64(buf, sizeof(buf), &len, "window_max_us", (long long)win_max);
            pps_append_i64(buf, sizeof(buf), &len, "overruns", (long long)overruns);
            pps_append_str(buf, sizeof(buf), &len, "mode", "qnx");
            pps_append_str(buf, sizeof(buf), &len, "fault", vm_fault_name(model.fault));
            if (stats_fd != -1 && write(stats_fd, buf, len) != (ssize_t)len) {
                perror("vss_feeder: write VSPPS.Feeder");
            }
            if (verbose) {
                printf("vss_feeder: ticks=%llu jitter p99=%lu us max=%lu us window=%lu us overruns=%llu speed=%.1f\n",
                       (unsigned long long)total, hist_pct(99.0, (unsigned long)total), jmax, win_max,
                       (unsigned long long)overruns, model.speed);
                fflush(stdout);
            }
            win_max = 0;
        }
    }

    rt_timer_destroy(tm);
    printf("vss_feeder: stopped after %llu ticks, max jitter %lu us\n", (unsigned long long)total, jmax);
    return 0;
}
