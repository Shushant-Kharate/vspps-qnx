/*
 * On-target tests for vsbrokerd (or a real pps server): the behaviour VSPPS relies on, checked
 * through the ordinary POSIX calls a PPS client makes.
 *
 *   ./test_broker_target [-r /pps]          needs a running broker at that mount
 *
 * Also measures write -> wake-up latency of a blocked ".all?wait,delta" reader (1000 samples).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int g_pass, g_fail;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static char g_dir[256];

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int op(const char *obj, const char *opts, int flags)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s%s", g_dir, obj, opts ? opts : "");
    return open(p, flags, 0666);
}

static int put(int fd, const char *s)
{
    return write(fd, s, strlen(s)) == (ssize_t)strlen(s) ? 0 : -1;
}

static ssize_t rd(int fd, char *buf, size_t cap)
{
    ssize_t n = read(fd, buf, cap - 1);
    buf[n > 0 ? n : 0] = '\0';
    return n;
}

/* ---- blocking reader thread */
typedef struct {
    int fd;
    char buf[4096];
    ssize_t n;
    int err;
    uint64_t t_done;
} reader_t;

static void *reader(void *arg)
{
    reader_t *r = arg;
    r->n = read(r->fd, r->buf, sizeof(r->buf) - 1);
    r->err = r->n < 0 ? errno : 0;
    r->t_done = now_ns();
    if (r->n > 0) r->buf[r->n] = '\0';
    return NULL;
}

static void on_usr1(int s) { (void)s; }

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    const char *root = "/pps";
    int opt;
    while ((opt = getopt(argc, argv, "r:")) != -1) {
        if (opt == 'r') root = optarg;
    }
    snprintf(g_dir, sizeof(g_dir), "%s/vsbroker_test_%d", root, (int)getpid());
    char buf[4096];

    /* directories */
    CHECK(mkdir(g_dir, 0777) == 0);
    CHECK(mkdir(g_dir, 0777) == -1 && errno == EEXIST);

    /* publish + full read */
    int w = op("Obj", NULL, O_WRONLY | O_CREAT);
    CHECK(w >= 0);
    CHECK(put(w, "Speed:n:42\nGear:s:D\n") == 0);
    int f = op("Obj", NULL, O_RDONLY);
    CHECK(rd(f, buf, sizeof(buf)) > 0 && strcmp(buf, "@Obj\nSpeed:n:42\nGear:s:D\n") == 0);
    close(f);
    /* small reads (toybox grep, head) get the whole object over several reads */
    f = op("Obj", NULL, O_RDONLY);
    size_t got = 0;
    char c1;
    while (got < sizeof(buf) - 1 && read(f, &c1, 1) == 1) buf[got++] = c1;
    buf[got] = '\0';
    CHECK(strcmp(buf, "@Obj\nSpeed:n:42\nGear:s:D\n") == 0);
    CHECK(pread(f, buf, 5, 5) == 5 && memcmp(buf, "Speed", 5) == 0);
    close(f);
    CHECK(op("Missing", NULL, O_RDONLY) == -1 && errno == ENOENT);

    /* bad lines are rejected as a whole */
    errno = 0;
    CHECK(write(w, "Speed:n:1\nno colons here\n", 25) == -1 && errno == EINVAL);

    /* delta: first read is everything, an identical write is not a change */
    int d = op("Obj", "?delta", O_RDONLY | O_NONBLOCK);
    CHECK(d >= 0);
    CHECK(rd(d, buf, sizeof(buf)) > 0 && strstr(buf, "Speed:n:42") && strstr(buf, "Gear:s:D"));
    CHECK(put(w, "Speed:n:42\n") == 0);
    errno = 0;
    CHECK(rd(d, buf, sizeof(buf)) == -1 && errno == EAGAIN);
    CHECK(put(w, "Speed:n:50\nGear:s:D\n") == 0);
    CHECK(rd(d, buf, sizeof(buf)) > 0 && strcmp(buf, "@Obj\nSpeed:n:50\n") == 0);
    CHECK(put(w, "-Gear\n") == 0);
    CHECK(rd(d, buf, sizeof(buf)) > 0 && strcmp(buf, "@Obj\n-Gear\n") == 0);

    /* poll(): POLLIN only when there is something new */
    struct pollfd p = { .fd = d, .events = POLLIN };
    CHECK(poll(&p, 1, 0) == 0);
    CHECK(put(w, "Speed:n:51\n") == 0);
    CHECK(poll(&p, 1, 100) == 1 && (p.revents & POLLIN));
    CHECK(rd(d, buf, sizeof(buf)) > 0);
    CHECK(poll(&p, 1, 0) == 0);

    /* ?nopersist is accepted */
    int np = op("Fast", "?nopersist", O_WRONLY | O_CREAT);
    CHECK(np >= 0 && put(np, "x:n:1\n") == 0);

    /* .all?wait,delta: two subscribers both block, both get the same change */
    int a1 = op(".all", "?wait,delta", O_RDONLY), a2 = op(".all", "?wait,delta", O_RDONLY);
    CHECK(a1 >= 0 && a2 >= 0);
    CHECK(rd(a1, buf, sizeof(buf)) > 0 && strstr(buf, "@Obj") && strstr(buf, "@Fast"));   /* initial state */
    CHECK(rd(a2, buf, sizeof(buf)) > 0);
    reader_t r1 = { .fd = a1 }, r2 = { .fd = a2 };
    pthread_t t1, t2;
    pthread_create(&t1, NULL, reader, &r1);
    pthread_create(&t2, NULL, reader, &r2);
    usleep(100000);
    CHECK(r1.t_done == 0 && r2.t_done == 0);   /* still blocked */
    CHECK(put(np, "x:n:2\n") == 0);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    CHECK(r1.n > 0 && strcmp(r1.buf, "@Fast\nx:n:2\n") == 0);
    CHECK(r2.n > 0 && strcmp(r2.buf, "@Fast\nx:n:2\n") == 0);

    /* a signal interrupts a blocked reader (io_unblock) */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    reader_t r3 = { .fd = a1 };
    pthread_t t3;
    pthread_create(&t3, NULL, reader, &r3);
    usleep(50000);
    pthread_kill(t3, SIGUSR1);
    pthread_join(t3, NULL);
    CHECK(r3.n == -1 && r3.err == EINTR);

    /* unlink is reported to .all subscribers as -@name */
    char path[512];
    snprintf(path, sizeof(path), "%s/Fast", g_dir);
    close(np);
    CHECK(unlink(path) == 0);
    CHECK(rd(a1, buf, sizeof(buf)) > 0 && strcmp(buf, "-@Fast\n") == 0);
    CHECK(rd(a2, buf, sizeof(buf)) > 0 && strcmp(buf, "-@Fast\n") == 0);

    /* directory listing */
    DIR *dir = opendir(g_dir);
    int seen = 0;
    struct dirent *e;
    while (dir && (e = readdir(dir))) seen += strcmp(e->d_name, "Obj") == 0;
    if (dir) closedir(dir);
    CHECK(seen == 1);

    /* latency: write -> blocked .all?wait,delta reader returns (same priority, 1000 samples) */
    enum { N = 1000 };
    static uint64_t lat[N];
    int ok = 0;
    for (int i = 0; i < N; i++) {
        reader_t r = { .fd = a1 };
        pthread_t t;
        pthread_create(&t, NULL, reader, &r);
        usleep(200);
        char line[64];
        snprintf(line, sizeof(line), "Speed:n:%d\n", 1000 + i);
        uint64_t t0 = now_ns();
        put(w, line);
        pthread_join(t, NULL);
        if (r.n > 0 && strstr(r.buf, line)) lat[ok++] = r.t_done - t0;
        rd(a2, buf, sizeof(buf));   /* keep the second subscriber drained */
    }
    CHECK(ok == N);
    if (ok > 0) {
        qsort(lat, (size_t)ok, sizeof(lat[0]), cmp_u64);
        printf("wake latency over %d samples: p50 %.1f us, p99 %.1f us, max %.1f us\n", ok,
               lat[ok / 2] / 1e3, lat[ok * 99 / 100] / 1e3, lat[ok - 1] / 1e3);
    }

    close(a1);
    close(a2);
    close(d);
    close(w);
    snprintf(path, sizeof(path), "%s/Obj", g_dir);
    unlink(path);
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
