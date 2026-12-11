/*
 * vss_guard - independent safety monitor for the VSS signal bus on PPS.
 *
 *  - reader thread (priority = supervisor - 1): blocking read of <root>/.all?wait,delta -> every
 *    change to every object; each block with _ts is also a heartbeat for its object, because
 *    delta mode leaves out attributes whose value did not change
 *  - validates each update against the generated table (range, rate of change, type, unknown)
 *  - supervisor loop (pulse timer, 20 Hz, higher priority) raises STALE when a periodic
 *    sensor stops publishing, and publishes publish->subscribe latency statistics
 *  - alerts go to PPS (<root>/VSPPS.Alerts), stdout and slog2 (view with `slog2info -b vss_guard`)
 *
 * usage: vss_guard [-r root] [-p priority] [-q]
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__QNX__) && !defined(VSPPS_NO_SLOG2)
#include <sys/slog2.h>
#define HAVE_SLOG2 1
#endif

#include "guard_core.h"
#include "ppsio.h"
#include "rt.h"
#include "vss_signals.h"

#define BUF_SZ      16384
#define MAX_ATTRS   64
#define LAT_BUCKETS 50000   /* 1 us buckets up to 50 ms */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static guard_t g_guard;
static const char *g_root = "/pps/vss";
static int g_alert_fd = -1;
static int g_quiet;
static unsigned long g_lat[LAT_BUCKETS + 1];
static unsigned long long g_lat_n, g_lat_max;
static volatile sig_atomic_t g_stop;
static int g_initial_dump = 1;   /* first .all read is the full current state, not fresh updates */
#ifdef HAVE_SLOG2
static slog2_buffer_t g_slog;
#endif

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* called with g_lock held */
static void on_alert(void *ctx, alert_kind_t kind, const char *path, const char *msg)
{
    (void)ctx;
    char buf[640];
    size_t len = 0;
    pps_append_i64(buf, sizeof(buf), &len, "count", (long long)g_guard.alerts);
    pps_append_str(buf, sizeof(buf), &len, "last", msg);
    pps_append_str(buf, sizeof(buf), &len, "last_path", path);
    pps_append_str(buf, sizeof(buf), &len, "last_kind", guard_kind_name(kind));
    pps_append_i64(buf, sizeof(buf), &len, "_ts", (long long)rt_now_ns());
    if (g_alert_fd != -1 && write(g_alert_fd, buf, len) != (ssize_t)len) {
        perror("vss_guard: write VSPPS.Alerts");
    }
    if (!g_quiet) {
        printf("vss_guard: ALERT %-7s %s: %s\n", guard_kind_name(kind), path, msg);
        fflush(stdout);
    }
#ifdef HAVE_SLOG2
    slog2f(g_slog, 0, kind == AL_STALE || kind == AL_RANGE ? SLOG2_ERROR : SLOG2_WARNING,
           "%s %s: %s", guard_kind_name(kind), path, msg);
#endif
}

/* collect one @object block, then validate it once _ts is known */
typedef struct {
    const char *obj;
    int n;
    const char *attr[MAX_ATTRS], *enc[MAX_ATTRS], *val[MAX_ATTRS];
    uint64_t ts, seq;
} block_t;

static void flush_block(block_t *b, uint64_t now)
{
    if (!b->obj || (b->n == 0 && !b->ts)) {
        b->obj = NULL;
        b->n = 0;
        b->ts = 0;
        b->seq = 0;
        return;
    }
    /* The first read is the current state. Its _ts may predate this run (a broker with
     * persistence, or a long-running feeder), so it is stamped with the receive time and kept out of the latency statistics. */
    uint64_t t = (b->ts && !g_initial_dump) ? b->ts : now;
    pthread_mutex_lock(&g_lock);
    if (b->ts && now >= b->ts && !g_initial_dump) {
        unsigned long long us = (now - b->ts) / 1000ull;
        g_lat[us > LAT_BUCKETS ? LAT_BUCKETS : us]++;
        g_lat_n++;
        if (us > g_lat_max) g_lat_max = us;
    }
    if (b->seq && guard_object_seq(&g_guard, b->obj, b->seq) && !g_quiet) {
        printf("vss_guard: publisher of %s restarted (_seq %llu); rate check resumes from its next value\n",
               b->obj, (unsigned long long)b->seq);
        fflush(stdout);
    }
    for (int i = 0; i < b->n; i++) {
        guard_update(&g_guard, b->obj, b->attr[i], b->enc[i], b->val[i], t);
    }
    if (b->ts) {
        /* delta mode omits unchanged attributes: the block itself is the publisher's heartbeat */
        guard_touch_object(&g_guard, b->obj, t);
    }
    pthread_mutex_unlock(&g_lock);
    b->obj = NULL;
    b->n = 0;
    b->ts = 0;
    b->seq = 0;
}

static void on_pps(void *ctx, pps_event_t ev, const char *obj, const char *attr, const char *enc, const char *value)
{
    block_t *b = ctx;
    if (ev == PPS_EV_OBJECT || ev == PPS_EV_OBJECT_DEL) {
        flush_block(b, rt_now_ns());
        b->obj = ev == PPS_EV_OBJECT ? obj : NULL;
        return;
    }
    if (ev != PPS_EV_ATTR) {
        return;
    }
    if (strcmp(attr, "_ts") == 0) {
        b->ts = strtoull(value, NULL, 10);
        return;
    }
    if (strcmp(attr, "_seq") == 0) {
        b->seq = strtoull(value, NULL, 10);
        return;
    }
    if (b->n < MAX_ATTRS) {
        b->attr[b->n] = attr;
        b->enc[b->n] = enc;
        b->val[b->n] = value;
        b->n++;
    }
}

static int g_reader_prio = 44;

static void *reader(void *arg)
{
    (void)arg;
    /* The validator must not be starved by the load it is watching: run just below the supervisor. */
    rt_set_priority(g_reader_prio);
    char path[256];
    snprintf(path, sizeof(path), "%s/.all?wait,delta", g_root);
    int fd = open(path, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "vss_guard: open %s: %s\n", path, strerror(errno));
        g_stop = 1;
        return NULL;
    }
    static char buf[BUF_SZ];
    block_t b;
    memset(&b, 0, sizeof(b));
    while (!g_stop) {
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("vss_guard: read");
            break;
        }
        if (n == 0) continue;
        buf[n] = '\0';
        uint64_t now = rt_now_ns();
        if (pps_parse(buf, on_pps, &b) < 0) {
            fprintf(stderr, "vss_guard: malformed PPS data ignored\n");
        }
        flush_block(&b, now);
        g_initial_dump = 0;
    }
    close(fd);
    return NULL;
}

static unsigned long long lat_pct(double pct)
{
    unsigned long long want = (unsigned long long)(pct / 100.0 * (double)g_lat_n), acc = 0;
    for (int i = 0; i <= LAT_BUCKETS; i++) {
        acc += g_lat[i];
        if (acc > want) return (unsigned long long)i;
    }
    return LAT_BUCKETS;
}

int main(int argc, char **argv)
{
    int prio = 45, opt;
    while ((opt = getopt(argc, argv, "r:p:q")) != -1) {
        switch (opt) {
        case 'r': g_root = optarg; break;
        case 'p': prio = atoi(optarg); break;
        case 'q': g_quiet = 1; break;
        default:
            fprintf(stderr, "usage: %s [-r root] [-p prio] [-q]\n", argv[0]);
            return 1;
        }
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

#ifdef HAVE_SLOG2
    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.buffer_set_name = "vss_guard";
    cfg.num_buffers = 1;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "alerts";
    cfg.buffer_config[0].num_pages = 4;
    if (slog2_register(&cfg, &g_slog, 0) == -1) {
        fprintf(stderr, "vss_guard: slog2_register failed, continuing without slog2\n");
    }
#endif

    char path[256];
    snprintf(path, sizeof(path), "%s/VSPPS.Alerts", g_root);
    g_alert_fd = open(path, O_WRONLY | O_CREAT, 0666);
    snprintf(path, sizeof(path), "%s/VSPPS.Latency", g_root);
    int lat_fd = open(path, O_WRONLY | O_CREAT, 0666);
    if (g_alert_fd == -1 || lat_fd == -1) {
        fprintf(stderr, "vss_guard: cannot create objects under %s: %s\n", g_root, strerror(errno));
        return 1;
    }
    guard_init(&g_guard, on_alert, NULL);

    g_reader_prio = prio > 1 ? prio - 1 : 0;
    pthread_t th;
    if (pthread_create(&th, NULL, reader, NULL) != 0) {
        perror("vss_guard: pthread_create");
        return 1;
    }
    /* supervisor runs above the reader and the feeder so staleness is detected even under load */
    rt_set_priority(prio);
    rt_timer_t *tm = rt_timer_create(50000000ull, prio);   /* 20 Hz */
    if (!tm) {
        return 1;
    }
    printf("vss_guard: watching %s/.all for %d signals (supervisor prio %d)\n", g_root, VSS_SIGNAL_COUNT, prio);
    fflush(stdout);

    int k = 0;
    while (!g_stop && rt_timer_wait(tm) == 0) {
        pthread_mutex_lock(&g_lock);
        guard_check_stale(&g_guard, rt_now_ns());
        if (++k % 20 == 0) {
            char buf[256];
            size_t len = 0;
            pps_append_i64(buf, sizeof(buf), &len, "samples", (long long)g_lat_n);
            pps_append_i64(buf, sizeof(buf), &len, "p50_us", (long long)lat_pct(50.0));
            pps_append_i64(buf, sizeof(buf), &len, "p99_us", (long long)lat_pct(99.0));
            pps_append_i64(buf, sizeof(buf), &len, "max_us", (long long)g_lat_max);
            pps_append_str(buf, sizeof(buf), &len, "mode", "qnx");
            if (write(lat_fd, buf, len) != (ssize_t)len) {
                perror("vss_guard: write VSPPS.Latency");
            }
        }
        pthread_mutex_unlock(&g_lock);
    }
    rt_timer_destroy(tm);
    printf("vss_guard: %lu alerts, %llu latency samples\n", g_guard.alerts, g_lat_n);
    return 0;
}
