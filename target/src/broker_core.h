/*
 * broker_core - the portable half of vsbrokerd, a PPS-compatible publish/subscribe broker.
 *
 * Object store, PPS text parsing/rendering and change tracking, with no QNX dependency, so it is
 * unit-tested on the host (target/tests/test_core.c). vsbrokerd.c wraps it in a QNX resource manager.
 *
 * Model (compatible with what PPS clients see):
 *  - an object is a file "<dir>/<name>" holding attributes "name:encoding:value"
 *  - every attribute change gets a global generation number; a subscriber remembers the last
 *    generation it has seen, so delta reads ("?delta") return exactly the attributes whose value
 *    changed since its previous read (a write of an identical value is not a change)
 *  - a directory's ".all" object merges every object of that directory, tracked per object
 */
#ifndef BROKER_CORE_H
#define BROKER_CORE_H

#include <stddef.h>
#include <stdint.h>

#define BK_MAX_OBJS   256
#define BK_MAX_ATTRS  48
#define BK_MAX_DIRS   32
#define BK_NAME_MAX   64
#define BK_ENC_MAX    16
#define BK_VAL_MAX    256
#define BK_PATH_MAX   160

typedef struct {
    char     name[BK_NAME_MAX];
    char     enc[BK_ENC_MAX];
    char     val[BK_VAL_MAX];
    uint64_t gen;        /* generation of the last change (set or delete) */
    int      deleted;
} bk_attr_t;

typedef struct {
    int       used;
    int       deleted;
    char      key[BK_PATH_MAX];   /* "vss/Vehicle" (relative to the mount point) */
    char      dir[BK_PATH_MAX];   /* "vss" ("" = mount point) */
    char      name[BK_NAME_MAX];  /* "Vehicle" */
    int       n;
    bk_attr_t a[BK_MAX_ATTRS];
    uint64_t  gen;                /* max generation of any change to this object */
} bk_obj_t;

/* Optional write policy: called for every set line of a write, before anything is applied.
 * Return 0 to allow it, or an errno (e.g. EINVAL) to refuse the whole write. */
typedef int (*bk_check_fn)(void *ctx, const bk_obj_t *o, const char *attr, const char *enc, const char *val);

typedef struct {
    bk_obj_t obj[BK_MAX_OBJS];
    char     dirs[BK_MAX_DIRS][BK_PATH_MAX];
    int      ndirs;
    uint64_t gen;
    bk_check_fn check;            /* NULL = accept any well-formed line (PPS behaviour) */
    void    *check_ctx;
} broker_t;

typedef struct {
    int wait;       /* ?wait: read() blocks until there is something new */
    int delta;      /* ?delta: only changes since this subscriber's previous read */
    int nopersist;  /* ?nopersist: accepted; vsbrokerd keeps everything in RAM anyway */
} bk_opts_t;

void bk_init(broker_t *b);

/* Split "vss/Vehicle?wait,delta" in place into the path and parsed options. Unknown options
 * are ignored (PPS has more, e.g. f=, notify=). */
void bk_split_opts(char *path, bk_opts_t *opts);

/* Directories. "" (the mount point) always exists. */
int  bk_dir_exists(const broker_t *b, const char *dir);
int  bk_mkdir(broker_t *b, const char *dir);          /* 0, EEXIST, ENOENT (no parent), ENOSPC, EINVAL */

/* Objects. key = "dir/name". */
bk_obj_t *bk_find(broker_t *b, const char *key);        /* NULL if absent or deleted */
bk_obj_t *bk_create(broker_t *b, const char *key, int *err);  /* finds, revives or creates */
int       bk_index(const broker_t *b, const bk_obj_t *o);
int       bk_unlink(broker_t *b, bk_obj_t *o);

/* Apply PPS-format text: "attr:enc:value" sets, "-attr" deletes, empty lines and "@obj" lines are
 * ignored. All lines are validated (format, then b->check if set) before anything is applied.
 * Returns 0, EINVAL, ENOSPC or the error returned by b->check. */
int bk_write(broker_t *b, bk_obj_t *o, const char *buf, size_t len);

/* Render "@name\n" plus every attribute. Returns bytes written (0 if it does not fit). */
size_t bk_render_full(const bk_obj_t *o, char *out, size_t cap);

/* Render the changes after generation `since` ("@name\n", changed "attr:enc:value" lines,
 * "-attr" for deletions). since == 0 means a first read: all current attributes. Returns 0 when
 * there is nothing new or it does not fit. */
size_t bk_render_delta(const bk_obj_t *o, uint64_t since, char *out, size_t cap);

/* .all: render every object of `dir` changed after since[i] (one slot per object index) and
 * advance since[i] for each object written. Objects that do not fit stay pending. A deleted
 * object that the subscriber had seen is reported as "-@name". */
size_t bk_render_dir_delta(const broker_t *b, const char *dir, uint64_t *since, char *out, size_t cap);
int    bk_dir_has_changes(const broker_t *b, const char *dir, const uint64_t *since);

/* Directory listing: the index-th child (sub-directory or live object) of dir.
 * Returns 1 and fills name/is_dir, or 0 at the end. */
int bk_list(const broker_t *b, const char *dir, int index, char *name, size_t cap, int *is_dir);

#endif
