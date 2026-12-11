/*
 * vss_gateway - HTTP + Server-Sent-Events bridge from the PPS signal bus to a browser cockpit.
 *
 *   GET  /               cockpit (web/index.html from -w dir)
 *   GET  /api/spec       generated VSS signal table as JSON
 *   GET  /api/snapshot   current value of every object under the root
 *   GET  /api/stream     SSE: one "pps" event per PPS change ({"o":obj,"a":{attr:value}})
 *   POST /api/set        {"path":"Vehicle.Cabin...Temperature","value":22}  actuators only, range checked
 *   POST /api/fault      {"fault":"tire_leak"}  writes VSPPS.Control (demo fault injection)
 *
 * The gateway never writes sensors: remote clients can only touch signals the VSS spec marks
 * as actuators, inside their declared range. Same API as the host mock (host/vspps/mock.py).
 *
 * usage: vss_gateway [-r root] [-l port] [-w webdir]
 */
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "gateway_core.h"
#include "ppsio.h"
#include "vss_signals.h"

#define MAX_OBJS     64
#define MAX_OBJ_ATTR 40
#define MAX_CLIENTS  16
#define BUF_SZ       16384

typedef struct {
    char name[96];
    int n;
    char attr[MAX_OBJ_ATTR][48];
    char json[MAX_OBJ_ATTR][128];   /* value already rendered as JSON */
} obj_cache_t;

static const char *g_root = "/pps/vss";
static const char *g_web = "./web";
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static obj_cache_t g_cache[MAX_OBJS];
static int g_ncache;
static int g_clients[MAX_CLIENTS];
static int g_nclients;

/* ---------------------------------------------------------------- helpers */

static int send_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = send(fd, buf, len, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static void reply(int fd, int code, const char *ctype, const char *body, size_t len)
{
    char hdr[256];
    const char *msg = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 404 ? "Not Found" : "Error";
    int h = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n", code, msg, ctype, len);
    send_all(fd, hdr, (size_t)h);
    send_all(fd, body, len);
}

static void reply_json(int fd, int code, const char *json)
{
    reply(fd, code, "application/json", json, strlen(json));
}

/* ---------------------------------------------------------------- PPS -> cache + SSE */

typedef struct {
    char *out;
    size_t cap, len;
    int nattr;
    obj_cache_t *obj;
} ev_ctx_t;

static obj_cache_t *cache_obj(const char *name)
{
    for (int i = 0; i < g_ncache; i++) {
        if (strcmp(g_cache[i].name, name) == 0) return &g_cache[i];
    }
    if (g_ncache == MAX_OBJS) return NULL;
    obj_cache_t *o = &g_cache[g_ncache++];
    memset(o, 0, sizeof(*o));
    snprintf(o->name, sizeof(o->name), "%s", name);
    return o;
}

static void cache_set(obj_cache_t *o, const char *attr, const char *json)
{
    for (int i = 0; i < o->n; i++) {
        if (strcmp(o->attr[i], attr) == 0) {
            snprintf(o->json[i], sizeof(o->json[i]), "%s", json);
            return;
        }
    }
    if (o->n < MAX_OBJ_ATTR) {
        snprintf(o->attr[o->n], sizeof(o->attr[0]), "%s", attr);
        snprintf(o->json[o->n], sizeof(o->json[0]), "%s", json);
        o->n++;
    }
}

static void broadcast(const char *msg, size_t len)
{
    for (int i = 0; i < g_nclients;) {
        if (send_all(g_clients[i], msg, len) != 0) {
            close(g_clients[i]);
            g_clients[i] = g_clients[--g_nclients];
        } else {
            i++;
        }
    }
}

static void end_event(ev_ctx_t *c)
{
    if (c->len > 0 && c->nattr > 0 && c->len + 4 < c->cap) {
        c->len += (size_t)snprintf(c->out + c->len, c->cap - c->len, "}}\n\n");
        broadcast(c->out, c->len);
    }
    c->len = 0;
    c->nattr = 0;
    c->obj = NULL;
}

/* called with g_lock held */
static void on_pps(void *ctx, pps_event_t ev, const char *obj, const char *attr, const char *enc, const char *value)
{
    ev_ctx_t *c = ctx;
    if (ev == PPS_EV_OBJECT || ev == PPS_EV_OBJECT_DEL) {
        end_event(c);
        if (ev == PPS_EV_OBJECT) {
            char esc[128];
            json_escape(esc, sizeof(esc), obj);
            c->obj = cache_obj(obj);
            c->len = (size_t)snprintf(c->out, c->cap, "event: pps\ndata: {\"o\":\"%s\",\"a\":{", esc);
        }
        return;
    }
    if (ev != PPS_EV_ATTR || !c->obj) {
        return;
    }
    char val[128], aesc[64];
    gw_render_value(val, sizeof(val), enc, value);
    json_escape(aesc, sizeof(aesc), attr);
    cache_set(c->obj, attr, val);
    if (c->len + strlen(aesc) + strlen(val) + 8 < c->cap) {
        c->len += (size_t)snprintf(c->out + c->len, c->cap - c->len, "%s\"%s\":%s", c->nattr ? "," : "", aesc, val);
        c->nattr++;
    }
}

static void *pps_reader(void *arg)
{
    (void)arg;
    char path[256];
    snprintf(path, sizeof(path), "%s/.all?wait,delta", g_root);
    int fd = open(path, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "vss_gateway: open %s: %s (start pps and vss_feeder first)\n", path, strerror(errno));
        exit(1);
    }
    static char buf[BUF_SZ], out[BUF_SZ * 2];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("vss_gateway: read");
            exit(1);
        }
        if (n == 0) continue;
        buf[n] = '\0';
        ev_ctx_t c = { out, sizeof(out), 0, 0, NULL };
        pthread_mutex_lock(&g_lock);
        pps_parse(buf, on_pps, &c);
        end_event(&c);
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

/* ---------------------------------------------------------------- writes (policy in gateway_core.c) */

static int pps_write_attr(const char *obj, const char *line)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", g_root, obj);
    int fd = open(path, O_WRONLY | O_CREAT, 0666);
    if (fd == -1) return -1;
    ssize_t n = write(fd, line, strlen(line));
    close(fd);
    return n == (ssize_t)strlen(line) ? 0 : -1;
}

static void handle_set(int fd, const char *body)
{
    const vss_signal_t *s = NULL;
    char line[256];
    const char *err = gw_validate_set(body, &s, line, sizeof(line));
    if (err) {
        char msg[128];
        snprintf(msg, sizeof(msg), "{\"ok\":false,\"error\":\"%s\"}", err);
        reply_json(fd, 400, msg);
        return;
    }
    if (pps_write_attr(s->obj, line) != 0) {
        reply_json(fd, 500, "{\"ok\":false,\"error\":\"pps write failed\"}");
        return;
    }
    reply_json(fd, 200, "{\"ok\":true}");
}

static void handle_fault(int fd, const char *body)
{
    char f[32];
    if (gw_validate_fault(body, f, sizeof(f)) != 0) {
        reply_json(fd, 400, "{\"ok\":false,\"error\":\"unknown fault\"}");
        return;
    }
    char line[64];
    snprintf(line, sizeof(line), "fault::%s\n", f);
    if (pps_write_attr("VSPPS.Control", line) != 0) {
        reply_json(fd, 500, "{\"ok\":false,\"error\":\"pps write failed\"}");
        return;
    }
    reply_json(fd, 200, "{\"ok\":true}");
}

static void handle_spec(int fd)
{
    static char out[BUF_SZ * 2];
    size_t len = (size_t)snprintf(out, sizeof(out),
                                  "{\"root\":\"%s\",\"mode\":\"qnx\",\"faults\":[\"none\",\"speed_spike\",\"tire_leak\",\"stale_steering\"],\"signals\":[",
                                  g_root);
    for (int i = 0; i < VSS_SIGNAL_COUNT && len < sizeof(out) - 512; i++) {
        const vss_signal_t *s = &vss_signals[i];
        const char *kind = s->kind == VSS_SENSOR ? "sensor" : s->kind == VSS_ACTUATOR ? "actuator" : "attribute";
        const char *dt = s->type == VSS_T_BOOL ? "boolean" : s->type == VSS_T_STRING ? "string"
                       : s->type == VSS_T_INT ? "int32" : "float";
        char mn[32] = "null", mx[32] = "null";
        if (s->has_min) snprintf(mn, sizeof(mn), "%g", s->min);
        if (s->has_max) snprintf(mx, sizeof(mx), "%g", s->max);
        len += (size_t)snprintf(out + len, sizeof(out) - len,
                                "%s{\"path\":\"%s\",\"obj\":\"%s\",\"attr\":\"%s\",\"kind\":\"%s\",\"datatype\":\"%s\","
                                "\"unit\":\"%s\",\"min\":%s,\"max\":%s,\"rate_hz\":%g}",
                                i ? "," : "", s->path, s->obj, s->attr, kind, dt, s->unit ? s->unit : "", mn, mx, s->rate_hz);
    }
    len += (size_t)snprintf(out + len, sizeof(out) - len, "]}");
    reply(fd, 200, "application/json", out, len);
}

static void handle_snapshot(int fd)
{
    static char out[BUF_SZ * 4];
    pthread_mutex_lock(&g_lock);
    size_t len = (size_t)snprintf(out, sizeof(out), "{");
    for (int i = 0; i < g_ncache && len < sizeof(out) - 256; i++) {
        len += (size_t)snprintf(out + len, sizeof(out) - len, "%s\"%s\":{", i ? "," : "", g_cache[i].name);
        for (int a = 0; a < g_cache[i].n && len < sizeof(out) - 256; a++) {
            len += (size_t)snprintf(out + len, sizeof(out) - len, "%s\"%s\":%s", a ? "," : "",
                                    g_cache[i].attr[a], g_cache[i].json[a]);
        }
        len += (size_t)snprintf(out + len, sizeof(out) - len, "}");
    }
    len += (size_t)snprintf(out + len, sizeof(out) - len, "}");
    pthread_mutex_unlock(&g_lock);
    reply(fd, 200, "application/json", out, len);
}

static void handle_file(int fd, const char *name, const char *ctype)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", g_web, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        reply_json(fd, 404, "{\"error\":\"cockpit not found; pass -w <dir containing index.html>\"}");
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *data = malloc((size_t)sz + 1);
    if (data && fread(data, 1, (size_t)sz, f) == (size_t)sz) {
        reply(fd, 200, ctype, data, (size_t)sz);
    } else {
        reply_json(fd, 500, "{\"error\":\"read failed\"}");
    }
    free(data);
    fclose(f);
}

/* ---------------------------------------------------------------- connections */

static void *client(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char req[8192];
    size_t got = 0;
    char *hdr_end = NULL;
    while (got < sizeof(req) - 1) {
        ssize_t n = recv(fd, req + got, sizeof(req) - 1 - got, 0);
        if (n <= 0) break;
        got += (size_t)n;
        req[got] = '\0';
        if ((hdr_end = strstr(req, "\r\n\r\n")) != NULL) {
            const char *cl = strstr(req, "Content-Length:");
            size_t want = cl ? (size_t)atoi(cl + 15) : 0;
            if (got >= (size_t)(hdr_end + 4 - req) + want) break;
        }
    }
    req[got] = '\0';
    if (!hdr_end) {
        close(fd);
        return NULL;
    }
    char method[8] = "", url[128] = "";
    sscanf(req, "%7s %127s", method, url);
    const char *body = hdr_end + 4;

    if (strcmp(method, "GET") == 0 && (strcmp(url, "/") == 0 || strcmp(url, "/index.html") == 0)) {
        handle_file(fd, "index.html", "text/html; charset=utf-8");
    } else if (strcmp(method, "GET") == 0 && strcmp(url, "/api/spec") == 0) {
        handle_spec(fd);
    } else if (strcmp(method, "GET") == 0 && strcmp(url, "/api/snapshot") == 0) {
        handle_snapshot(fd);
    } else if (strcmp(method, "GET") == 0 && strcmp(url, "/api/stream") == 0) {
        static const char hdr[] = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                                  "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
        char hello[160];
        int hl = snprintf(hello, sizeof(hello), "event: hello\ndata: {\"mode\":\"qnx\",\"root\":\"%s\"}\n\n", g_root);
        struct timeval tv = { 1, 0 };   /* a stuck browser must never stall the PPS reader */
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        pthread_mutex_lock(&g_lock);
        if (g_nclients < MAX_CLIENTS && send_all(fd, hdr, sizeof(hdr) - 1) == 0 && send_all(fd, hello, (size_t)hl) == 0) {
            g_clients[g_nclients++] = fd;   /* ownership moves to the broadcaster */
            fd = -1;
        }
        pthread_mutex_unlock(&g_lock);
    } else if (strcmp(method, "POST") == 0 && strcmp(url, "/api/set") == 0) {
        handle_set(fd, body);
    } else if (strcmp(method, "POST") == 0 && strcmp(url, "/api/fault") == 0) {
        handle_fault(fd, body);
    } else {
        reply_json(fd, 404, "{\"error\":\"not found\"}");
    }
    if (fd != -1) close(fd);
    return NULL;
}

int main(int argc, char **argv)
{
    int port = 8080, opt;
    while ((opt = getopt(argc, argv, "r:l:w:")) != -1) {
        switch (opt) {
        case 'r': g_root = optarg; break;
        case 'l': port = atoi(optarg); break;
        case 'w': g_web = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-r root] [-l port] [-w webdir]\n", argv[0]);
            return 1;
        }
    }
    signal(SIGPIPE, SIG_IGN);

    pthread_t th;
    if (pthread_create(&th, NULL, pps_reader, NULL) != 0) {
        perror("vss_gateway: pthread_create");
        return 1;
    }

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (ls == -1 || bind(ls, (struct sockaddr *)&a, sizeof(a)) == -1 || listen(ls, 16) == -1) {
        perror("vss_gateway: listen");
        return 1;
    }
    printf("vss_gateway: http://<target-ip>:%d/  (PPS root %s, web %s)\n", port, g_root, g_web);
    fflush(stdout);
    for (;;) {
        int c = accept(ls, NULL, NULL);
        if (c == -1) {
            if (errno == EINTR) continue;
            perror("vss_gateway: accept");
            continue;
        }
        pthread_t t;
        if (pthread_create(&t, NULL, client, (void *)(intptr_t)c) == 0) {
            pthread_detach(t);
        } else {
            close(c);
        }
    }
}
