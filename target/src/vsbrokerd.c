/*
 * vsbrokerd - a PPS-compatible vehicle-signal broker written as a QNX resource manager.
 *
 * QNX SDP 8.0 from QNX Everywhere ships no pps server, so VSPPS brings its own. It takes over a
 * path (default /pps) and serves the subset of PPS that VSPPS and ordinary PPS clients use:
 *
 *   mkdir /pps/vss                       directories
 *   open("/pps/vss/Obj", O_CREAT|O_WRONLY), write "attr:enc:value\n..."     publish
 *   open("/pps/vss/Obj?delta"), read     only attributes whose value changed since the last read
 *   open("/pps/vss/.all?wait,delta")     every change in the directory, read() blocks until one
 *   poll()/select()/ionotify             POLLIN when a subscriber has something new to read
 *   ?nopersist                           accepted (vsbrokerd keeps everything in RAM anyway)
 *   "-attr" lines, unlink(), ls          attribute and object deletion, directory listing
 *
 * Not implemented: persistence to disk, ?f= filters, server objects, the 'critical' and 'notify='
 * options, backlog purge notices.
 *
 * Design: one thread, one channel. The object store, PPS text handling and per-subscriber change
 * tracking are in broker_core.c (portable, unit-tested on the host). This file is the resource
 * manager glue: io_open/io_read/io_write/io_notify/io_unblock/io_close and the connect handlers
 * for mkdir and unlink. A read with nothing new on a ?wait handle is not replied to; the client
 * stays REPLY-blocked until a write makes data available, then the write handler replies to it.
 * Message-driven priority inheritance means the broker runs at the priority of the client it is
 * serving (the 100 Hz SCHED_FIFO feeder lifts it, a low-priority writer does not).
 *
 * Strict mode (-s <dir>, e.g. -s vss): writes to objects in <dir> are checked against the generated
 * VSS table before they are applied (vss_policy.c). A write with an unknown attribute, a wrong type or
 * an out-of-range value fails with EINVAL; nothing is applied and no subscriber sees it.
 *
 *   vsbrokerd [-m mount] [-s dir] [-v]          default mount /pps, strict mode off
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct bocb;
#define IOFUNC_OCB_T struct bocb
#define RESMGR_OCB_T struct bocb
#include <dirent.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/stat.h>

#include "broker_core.h"
#include "vss_policy.h"

#define IO_BUF (64 * 1024)

enum { K_DIR, K_OBJ, K_ALL };

struct bocb {
    iofunc_ocb_t     hdr;          /* must be first */
    int              kind;
    int              obj;          /* K_OBJ: index into broker obj[] */
    char             dir[BK_PATH_MAX];   /* K_DIR, K_ALL */
    bk_opts_t        o;
    int              nonblock;
    int              read_once;    /* full mode: first read done */
    uint64_t         since;        /* K_OBJ: last generation delivered */
    uint64_t        *dsince;       /* K_ALL: per object */
    int              blocked;      /* rcvid of a reader waiting for data, or -1 */
    size_t           blocked_n;
    char            *pend;         /* rendered but not yet read (clients may read in small chunks) */
    size_t           pend_len, pend_off;
    iofunc_notify_t  notify[3];
    struct bocb     *next;
};

static broker_t       g_b;
static struct bocb   *g_ocbs;
static iofunc_attr_t  g_dir_attr, g_obj_attr;
static int            g_verbose;
static char           g_buf[IO_BUF];
static unsigned long  g_writes, g_wakeups, g_rejected;
static const char    *g_strict_dir;          /* -s: directory whose objects follow the VSS spec */

/* strict mode: refuse a line that breaks the VSS spec (see vss_policy.h) */
static int strict_check(void *ctx, const bk_obj_t *o, const char *attr, const char *enc, const char *val)
{
    (void)ctx;
    if (strcmp(o->dir, g_strict_dir) != 0) return 0;
    char why[160];
    int rc = vss_policy_check(o->name, attr, enc, val, why, sizeof(why));
    if (rc != 0) {
        g_rejected++;
        /* a faulty publisher may retry 100 times a second: log the first 20, then every 1000th */
        if (g_verbose || g_rejected <= 20 || g_rejected % 1000 == 0) {
            printf("vsbrokerd: rejected write #%lu to %s/%s: %s\n", g_rejected, o->dir, o->name, why);
        }
    }
    return rc;
}

/* ---------------------------------------------------------------- read side */

static int has_data(const struct bocb *c)
{
    if (c->pend_off < c->pend_len) return 1;
    switch (c->kind) {
    case K_OBJ: {
        const bk_obj_t *o = &g_b.obj[c->obj];
        if (o->deleted) return o->gen > c->since;   /* report the deletion once */
        if (!c->read_once) return !c->o.delta || o->gen > 0;
        return o->gen > c->since;
    }
    case K_ALL:
        return bk_dir_has_changes(&g_b, c->dir, c->dsince) || (!c->read_once && !c->o.delta);
    default:
        return 1;
    }
}

/* Full mode .all: every object of the directory (first read) or every changed one (later reads). */
static size_t render_dir_full(struct bocb *c, char *out, size_t cap)
{
    size_t len = 0;
    for (int i = 0; i < BK_MAX_OBJS; i++) {
        bk_obj_t *o = &g_b.obj[i];
        if (!o->used || o->deleted || strcmp(o->dir, c->dir) != 0) continue;
        if (c->read_once && o->gen <= c->dsince[i]) continue;
        size_t n = bk_render_full(o, out + len, cap - len);
        if (n == 0) break;
        len += n;
        c->dsince[i] = o->gen;
    }
    return len;
}

/* Produce the bytes for one read. Returns -1 when there is nothing new. */
static long produce(struct bocb *c, char *out, size_t cap)
{
    if (!has_data(c)) return -1;
    size_t n = 0;
    if (c->kind == K_OBJ) {
        bk_obj_t *o = &g_b.obj[c->obj];
        if (o->deleted) {
            n = (size_t)snprintf(out, cap, "-@%s\n", o->name);
        } else if (c->o.delta) {
            n = bk_render_delta(o, c->since, out, cap);
        } else {
            n = bk_render_full(o, out, cap);
        }
        c->since = o->gen;
    } else if (c->kind == K_ALL) {
        n = c->o.delta ? bk_render_dir_delta(&g_b, c->dir, c->dsince, out, cap) : render_dir_full(c, out, cap);
    }
    c->read_once = 1;
    if (n == 0 && c->kind == K_ALL && c->o.delta) return -1;   /* only unseen deletions etc. */
    return (long)n;
}

/* Copy up to cap bytes for one read: the rest of the previous rendering first, otherwise a new
 * rendering. A reader with a small buffer (toybox grep reads in small chunks) gets the object
 * over several reads instead of a truncated one. Returns -1 when there is nothing new. */
static long serve(struct bocb *c, char *out, size_t cap)
{
    if (c->pend_off >= c->pend_len) {
        long n = produce(c, g_buf, IO_BUF);
        if (n <= 0) return n;
        char *p = realloc(c->pend, (size_t)n);
        if (!p) return -1;
        memcpy(p, g_buf, (size_t)n);
        c->pend = p;
        c->pend_len = (size_t)n;
        c->pend_off = 0;
    }
    size_t k = c->pend_len - c->pend_off;
    if (k > cap) k = cap;
    memmove(out, c->pend + c->pend_off, k);
    c->pend_off += k;
    return (long)k;
}

static void wake_subscribers(void)
{
    for (struct bocb *c = g_ocbs; c; c = c->next) {
        if (c->blocked != -1 && has_data(c)) {
            size_t cap = c->blocked_n < IO_BUF ? c->blocked_n : IO_BUF;
            long n = serve(c, g_buf, cap);
            if (n >= 0) {
                MsgReply(c->blocked, n, g_buf, (size_t)n);
                c->blocked = -1;
                g_wakeups++;
            }
        }
        if (c->kind != K_DIR && has_data(c)) {
            iofunc_notify_trigger(c->notify, 1, IOFUNC_NOTIFY_INPUT);
        }
    }
}

static int read_dir(resmgr_context_t *ctp, io_read_t *msg, struct bocb *c)
{
    size_t cap = msg->i.nbytes < IO_BUF ? msg->i.nbytes : IO_BUF, len = 0;
    for (;;) {
        char name[BK_NAME_MAX];
        int is_dir;
        if (!bk_list(&g_b, c->dir, (int)c->hdr.offset, name, sizeof(name), &is_dir)) break;
        size_t nl = strlen(name);
        size_t rec = dirent_calc_reclen(nl + 1);
        if (len + rec > cap) break;
        struct dirent *d = (struct dirent *)(void *)(g_buf + len);
        memset(d, 0, rec);
        d->d_ino = (ino_t)(c->hdr.offset + 2);
        d->d_offset = c->hdr.offset;
        d->d_reclen = (int16_t)rec;
        d->d_namelen = (int16_t)nl;
        memcpy(d->d_name, name, nl + 1);
        len += rec;
        c->hdr.offset++;
    }
    _IO_SET_READ_NBYTES(ctp, len);
    return _RESMGR_PTR(ctp, g_buf, len);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, struct bocb *c)
{
    int nonblock, rc;
    if ((rc = iofunc_read_verify(ctp, msg, &c->hdr, &nonblock)) != EOK) return rc;
    unsigned xtype = msg->i.xtype & _IO_XTYPE_MASK;
    if (c->kind == K_DIR) {
        /* QNX 8.0 readdir() sends _IO_XTYPE_READDIR; plain read() of a directory is NONE */
        if (xtype != _IO_XTYPE_NONE && xtype != _IO_XTYPE_READDIR) return ENOSYS;
        return read_dir(ctp, msg, c);
    }
    size_t cap = msg->i.nbytes < IO_BUF ? msg->i.nbytes : IO_BUF;

    if (!c->o.delta && !c->o.wait) {
        /* Plain open: ordinary file semantics on the current contents, so cat, grep, head and
         * pread() work (file offset, EOF, _IO_XTYPE_OFFSET). */
        if (xtype != _IO_XTYPE_NONE && xtype != _IO_XTYPE_OFFSET) return ENOSYS;
        uint64_t off = c->hdr.offset;
        if (xtype == _IO_XTYPE_OFFSET) off = (uint64_t)((struct _xtype_offset *)(&msg->i + 1))->offset;
        size_t len = 0;
        if (c->kind == K_OBJ) {
            const bk_obj_t *o = &g_b.obj[c->obj];
            if (!o->deleted) len = bk_render_full(o, g_buf, IO_BUF);
        } else {
            for (int i = 0; i < BK_MAX_OBJS; i++) {
                const bk_obj_t *o = &g_b.obj[i];
                if (!o->used || o->deleted || strcmp(o->dir, c->dir) != 0) continue;
                size_t n = bk_render_full(o, g_buf + len, IO_BUF - len);
                if (n == 0) break;
                len += n;
            }
        }
        size_t k = off < len ? len - (size_t)off : 0;
        if (k > cap) k = cap;
        if (k > 0) memmove(g_buf, g_buf + off, k);
        if (xtype == _IO_XTYPE_NONE) c->hdr.offset += (off_t)k;
        _IO_SET_READ_NBYTES(ctp, k);
        return _RESMGR_PTR(ctp, g_buf, k);
    }
    if (xtype != _IO_XTYPE_NONE) return ENOSYS;

    long n = serve(c, g_buf, cap);
    if (n >= 0) {
        _IO_SET_READ_NBYTES(ctp, n);
        return _RESMGR_PTR(ctp, g_buf, (size_t)n);
    }
    if (c->o.wait || !nonblock) {
        if (c->o.wait) {
            if (c->blocked != -1) return EBUSY;     /* one blocked reader per open */
            c->blocked = ctp->rcvid;
            c->blocked_n = msg->i.nbytes;
            return _RESMGR_NOREPLY;
        }
        _IO_SET_READ_NBYTES(ctp, 0);                /* nothing new, no ?wait: end of file */
        return _RESMGR_NPARTS(0);
    }
    return EAGAIN;
}

static int io_unblock(resmgr_context_t *ctp, io_pulse_t *msg, struct bocb *c)
{
    if (c->blocked != -1) {
        MsgError(c->blocked, EINTR);
        c->blocked = -1;
    }
    return _RESMGR_NOREPLY;
}

static int io_notify(resmgr_context_t *ctp, io_notify_t *msg, struct bocb *c)
{
    int trig = _NOTIFY_COND_OUTPUT;
    if (c->kind != K_DIR && has_data(c)) trig |= _NOTIFY_COND_INPUT;
    return iofunc_notify(ctp, msg, c->notify, trig, NULL, NULL);
}

/* ---------------------------------------------------------------- write side */

static int io_write(resmgr_context_t *ctp, io_write_t *msg, struct bocb *c)
{
    int nonblock, rc;
    if ((rc = iofunc_write_verify(ctp, msg, &c->hdr, &nonblock)) != EOK) return rc;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (c->kind != K_OBJ) return EBADF;
    size_t n = msg->i.nbytes;
    if (n > IO_BUF) return EMSGSIZE;
    if (resmgr_msgget(ctp, g_buf, n, sizeof(msg->i)) != (ssize_t)n) return EFAULT;
    bk_obj_t *o = &g_b.obj[c->obj];
    if (o->deleted) return ENOENT;
    if ((rc = bk_write(&g_b, o, g_buf, n)) != 0) return rc;
    g_writes++;
    _IO_SET_WRITE_NBYTES(ctp, n);
    wake_subscribers();
    return _RESMGR_NPARTS(0);
}

/* ---------------------------------------------------------------- open/close */

static void strip_slashes(char *p)
{
    size_t n = strlen(p);
    while (n > 0 && p[n - 1] == '/') p[--n] = '\0';
}

static int io_open(resmgr_context_t *ctp, io_open_t *msg, void *handle, void *extra)
{
    char path[BK_PATH_MAX + 64];
    bk_opts_t opts;
    if (strlen(msg->connect.path) >= sizeof(path)) return ENAMETOOLONG;
    snprintf(path, sizeof(path), "%s", msg->connect.path);
    bk_split_opts(path, &opts);
    strip_slashes(path);

    unsigned ioflag = msg->connect.ioflag;
    int kind, obj = -1, rc;
    char dir[BK_PATH_MAX] = "";
    iofunc_attr_t *attr = &g_obj_attr;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;

    if (bk_dir_exists(&g_b, path)) {
        kind = K_DIR;
        attr = &g_dir_attr;
        snprintf(dir, sizeof(dir), "%s", path);
    } else if (strcmp(base, ".all") == 0) {
        kind = K_ALL;
        size_t dl = (size_t)(base - path);
        if (dl > 0) dl--;                           /* drop the '/' before .all */
        memcpy(dir, path, dl);
        dir[dl] = '\0';
        if (!bk_dir_exists(&g_b, dir)) return ENOENT;
        if ((ioflag & _IO_FLAG_WR)) return EACCES;
    } else {
        kind = K_OBJ;
        bk_obj_t *o = bk_find(&g_b, path);
        if (o && (ioflag & O_CREAT) && (ioflag & O_EXCL)) return EEXIST;
        if (!o) {
            if (!(ioflag & O_CREAT)) return ENOENT;
            int err;
            o = bk_create(&g_b, path, &err);
            if (!o) return err;
            if (g_verbose) printf("vsbrokerd: created %s\n", path);
        }
        obj = bk_index(&g_b, o);
    }
    if ((rc = iofunc_open(ctp, msg, attr, NULL, NULL)) != EOK) return rc;

    struct bocb *c = calloc(1, sizeof(*c));
    if (!c) return ENOMEM;
    if (kind == K_ALL && !(c->dsince = calloc(BK_MAX_OBJS, sizeof(uint64_t)))) {
        free(c);
        return ENOMEM;
    }
    c->kind = kind;
    c->obj = obj;
    c->o = opts;
    c->blocked = -1;
    snprintf(c->dir, sizeof(c->dir), "%s", dir);
    IOFUNC_NOTIFY_INIT(c->notify);
    if ((rc = iofunc_ocb_attach(ctp, msg, &c->hdr, attr, NULL)) != EOK) {
        free(c->dsince);
        free(c);
        return rc;
    }
    c->next = g_ocbs;
    g_ocbs = c;
    return EOK;
}

static int io_close(resmgr_context_t *ctp, void *reserved, struct bocb *c)
{
    if (c->blocked != -1) MsgError(c->blocked, EBADF);
    iofunc_notify_remove(ctp, c->notify);
    for (struct bocb **pp = &g_ocbs; *pp; pp = &(*pp)->next) {
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    }
    iofunc_ocb_detach(ctp, &c->hdr);
    free(c->pend);
    free(c->dsince);
    free(c);
    return EOK;
}

static int io_mknod(resmgr_context_t *ctp, io_mknod_t *msg, void *handle, void *reserved)
{
    if (!S_ISDIR(msg->connect.mode)) return ENOTSUP;
    char path[BK_PATH_MAX];
    if (strlen(msg->connect.path) >= sizeof(path)) return ENAMETOOLONG;
    snprintf(path, sizeof(path), "%s", msg->connect.path);
    strip_slashes(path);
    int rc = bk_mkdir(&g_b, path);
    if (rc == 0 && g_verbose) printf("vsbrokerd: mkdir %s\n", path);
    return rc;
}

static int io_unlink(resmgr_context_t *ctp, io_unlink_t *msg, void *handle, void *reserved)
{
    char path[BK_PATH_MAX];
    if (strlen(msg->connect.path) >= sizeof(path)) return ENAMETOOLONG;
    snprintf(path, sizeof(path), "%s", msg->connect.path);
    strip_slashes(path);
    if (bk_dir_exists(&g_b, path)) return ENOTSUP;
    bk_obj_t *o = bk_find(&g_b, path);
    if (!o) return ENOENT;
    bk_unlink(&g_b, o);
    wake_subscribers();
    return EOK;
}

int main(int argc, char **argv)
{
    const char *mount = "/pps";
    int opt;
    while ((opt = getopt(argc, argv, "m:s:v")) != -1) {
        switch (opt) {
        case 'm': mount = optarg; break;
        case 's': g_strict_dir = optarg; break;
        case 'v': g_verbose = 1; break;
        default:
            fprintf(stderr, "usage: %s [-m mount] [-s dir] [-v]\n", argv[0]);
            return 1;
        }
    }
    struct stat st;
    if (stat(mount, &st) == 0) {
        fprintf(stderr, "vsbrokerd: %s already exists (a pps server or another vsbrokerd?)\n", mount);
        return 1;
    }
    bk_init(&g_b);
    if (g_strict_dir) {
        g_b.check = strict_check;
    }

    dispatch_t *dpp = dispatch_create();
    if (!dpp) {
        perror("vsbrokerd: dispatch_create");
        return 1;
    }
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    cf.open = io_open;
    cf.mknod = io_mknod;
    cf.unlink = io_unlink;
    iof.read = io_read;
    iof.write = io_write;
    iof.notify = io_notify;
    iof.unblock = io_unblock;
    iof.close_ocb = io_close;

    iofunc_attr_init(&g_dir_attr, S_IFDIR | 0777, NULL, NULL);
    iofunc_attr_init(&g_obj_attr, S_IFREG | 0666, NULL, NULL);

    resmgr_attr_t ra;
    memset(&ra, 0, sizeof(ra));
    ra.nparts_max = 1;
    ra.msg_max_size = 4096;
    if (resmgr_attach(dpp, &ra, mount, _FTYPE_ANY, _RESMGR_FLAG_DIR, &cf, &iof, &g_dir_attr) == -1) {
        fprintf(stderr, "vsbrokerd: resmgr_attach %s: %s\n", mount, strerror(errno));
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);               /* log lines show up promptly in a file */
    printf("vsbrokerd: serving PPS-compatible objects at %s\n", mount);
    if (g_strict_dir) {
        printf("vsbrokerd: strict mode: writes to %s/%s/ must follow the VSS spec\n", mount, g_strict_dir);
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) {
            if (errno == EINTR) continue;
            perror("vsbrokerd: dispatch_block");
            return 1;
        }
        dispatch_handler(ctp);
    }
}
