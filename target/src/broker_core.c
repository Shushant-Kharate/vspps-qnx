#include "broker_core.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

void bk_init(broker_t *b)
{
    memset(b, 0, sizeof(*b));
}

void bk_split_opts(char *path, bk_opts_t *opts)
{
    memset(opts, 0, sizeof(*opts));
    char *q = strchr(path, '?');
    if (!q) {
        return;
    }
    *q++ = '\0';
    while (*q) {
        char *end = strchr(q, ',');
        size_t n = end ? (size_t)(end - q) : strlen(q);
        if (n == 4 && strncmp(q, "wait", 4) == 0) opts->wait = 1;
        else if (n == 5 && strncmp(q, "delta", 5) == 0) opts->delta = 1;
        else if (n == 9 && strncmp(q, "nopersist", 9) == 0) opts->nopersist = 1;
        q += n;
        if (*q == ',') q++;
    }
}

static void split_key(const char *key, char *dir, char *name)
{
    const char *slash = strrchr(key, '/');
    if (slash) {
        size_t n = (size_t)(slash - key);
        memcpy(dir, key, n);
        dir[n] = '\0';
        snprintf(name, BK_NAME_MAX, "%s", slash + 1);
    } else {
        dir[0] = '\0';
        snprintf(name, BK_NAME_MAX, "%s", key);
    }
}

static int valid_name(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n == 0 || n >= max || s[0] == '.') return 0;
    for (; *s; s++) {
        if (*s == '@' || *s == '?' || *s == '/' || *s == '\n' || *s == ':') return 0;
    }
    return 1;
}

int bk_dir_exists(const broker_t *b, const char *dir)
{
    if (dir[0] == '\0') return 1;
    for (int i = 0; i < b->ndirs; i++) {
        if (strcmp(b->dirs[i], dir) == 0) return 1;
    }
    return 0;
}

int bk_mkdir(broker_t *b, const char *dir)
{
    if (strlen(dir) >= BK_PATH_MAX || dir[0] == '/') return EINVAL;
    if (bk_dir_exists(b, dir)) return EEXIST;
    char parent[BK_PATH_MAX], name[BK_NAME_MAX];
    split_key(dir, parent, name);
    if (!valid_name(name, BK_NAME_MAX)) return EINVAL;
    if (!bk_dir_exists(b, parent)) return ENOENT;
    if (bk_find(b, dir)) return EEXIST;               /* an object already has that name */
    if (b->ndirs == BK_MAX_DIRS) return ENOSPC;
    snprintf(b->dirs[b->ndirs++], BK_PATH_MAX, "%s", dir);
    return 0;
}

bk_obj_t *bk_find(broker_t *b, const char *key)
{
    for (int i = 0; i < BK_MAX_OBJS; i++) {
        if (b->obj[i].used && !b->obj[i].deleted && strcmp(b->obj[i].key, key) == 0) return &b->obj[i];
    }
    return NULL;
}

int bk_index(const broker_t *b, const bk_obj_t *o)
{
    return (int)(o - b->obj);
}

bk_obj_t *bk_create(broker_t *b, const char *key, int *err)
{
    *err = 0;
    if (strlen(key) >= BK_PATH_MAX) {
        *err = ENAMETOOLONG;
        return NULL;
    }
    bk_obj_t *o = bk_find(b, key);
    if (o) return o;
    char dir[BK_PATH_MAX], name[BK_NAME_MAX];
    split_key(key, dir, name);
    if (!valid_name(name, BK_NAME_MAX)) {
        *err = EINVAL;
        return NULL;
    }
    if (!bk_dir_exists(b, dir)) {
        *err = ENOENT;
        return NULL;
    }
    if (bk_dir_exists(b, key)) {
        *err = EISDIR;
        return NULL;
    }
    bk_obj_t *slot = NULL;
    for (int i = 0; i < BK_MAX_OBJS; i++) {          /* revive a deleted object of the same name first */
        if (b->obj[i].used && b->obj[i].deleted && strcmp(b->obj[i].key, key) == 0) {
            slot = &b->obj[i];
            break;
        }
    }
    for (int i = 0; !slot && i < BK_MAX_OBJS; i++) {
        if (!b->obj[i].used) slot = &b->obj[i];
    }
    if (!slot) {
        *err = ENOSPC;
        return NULL;
    }
    uint64_t keep_gen = slot->gen;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    snprintf(slot->key, sizeof(slot->key), "%s", key);
    snprintf(slot->dir, sizeof(slot->dir), "%s", dir);
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    slot->gen = keep_gen > 0 ? ++b->gen : 0;         /* a revived object is a change for .all readers */
    return slot;
}

int bk_unlink(broker_t *b, bk_obj_t *o)
{
    o->deleted = 1;
    o->n = 0;
    o->gen = ++b->gen;
    return 0;
}

/* One parsed line of a write. */
typedef struct {
    int del;
    char name[BK_NAME_MAX], enc[BK_ENC_MAX], val[BK_VAL_MAX];
} line_t;

static int parse_line(const char *s, size_t n, line_t *l)
{
    memset(l, 0, sizeof(*l));
    if (n > 0 && s[0] == '-') {
        if (n - 1 == 0 || n - 1 >= BK_NAME_MAX) return EINVAL;
        memcpy(l->name, s + 1, n - 1);
        l->del = 1;
        return 0;
    }
    const char *c1 = memchr(s, ':', n);
    const char *c2 = c1 ? memchr(c1 + 1, ':', n - (size_t)(c1 + 1 - s)) : NULL;
    if (!c1 || !c2 || c1 == s) return EINVAL;
    size_t ln = (size_t)(c1 - s), le = (size_t)(c2 - c1 - 1), lv = n - (size_t)(c2 + 1 - s);
    if (ln >= BK_NAME_MAX || le >= BK_ENC_MAX || lv >= BK_VAL_MAX) return EINVAL;
    memcpy(l->name, s, ln);
    memcpy(l->enc, c1 + 1, le);
    memcpy(l->val, c2 + 1, lv);
    char first = l->name[0];
    if (!((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') || first == '_')) return EINVAL;
    return 0;
}

static bk_attr_t *find_attr(bk_obj_t *o, const char *name)
{
    for (int i = 0; i < o->n; i++) {
        if (strcmp(o->a[i].name, name) == 0) return &o->a[i];
    }
    return NULL;
}

static int for_each_line(const char *buf, size_t len, bk_obj_t *o, broker_t *b, int apply)
{
    size_t pos = 0;
    int new_attrs = 0;
    while (pos < len) {
        const char *s = buf + pos;
        const char *nl = memchr(s, '\n', len - pos);
        size_t n = nl ? (size_t)(nl - s) : len - pos;
        pos += n + (nl ? 1 : 0);
        if (n > 0 && s[n - 1] == '\r') n--;
        if (n == 0 || s[0] == '@') continue;
        line_t l;
        if (parse_line(s, n, &l) != 0) return EINVAL;
        bk_attr_t *a = find_attr(o, l.name);
        if (!apply) {
            if (!l.del && b->check) {
                int rc = b->check(b->check_ctx, o, l.name, l.enc, l.val);
                if (rc != 0) return rc;
            }
            if (!a && !l.del) new_attrs++;
            continue;
        }
        if (l.del) {
            if (a && !a->deleted) {
                a->deleted = 1;
                a->gen = o->gen = ++b->gen;
            }
            continue;
        }
        if (a && !a->deleted && strcmp(a->enc, l.enc) == 0 && strcmp(a->val, l.val) == 0) {
            continue;                                   /* same value: not a change, no delta */
        }
        if (!a) {
            a = &o->a[o->n++];
            snprintf(a->name, sizeof(a->name), "%s", l.name);
        }
        snprintf(a->enc, sizeof(a->enc), "%s", l.enc);
        snprintf(a->val, sizeof(a->val), "%s", l.val);
        a->deleted = 0;
        a->gen = o->gen = ++b->gen;
    }
    if (!apply && o->n + new_attrs > BK_MAX_ATTRS) return ENOSPC;
    return 0;
}

int bk_write(broker_t *b, bk_obj_t *o, const char *buf, size_t len)
{
    int rc = for_each_line(buf, len, o, b, 0);         /* validate everything first: all or nothing */
    if (rc != 0) return rc;
    return for_each_line(buf, len, o, b, 1);
}

static int put(char *out, size_t cap, size_t *len, const char *fmt1, const char *a, const char *b, const char *c)
{
    int n = snprintf(out + *len, cap - *len, fmt1, a, b, c);
    if (n < 0 || *len + (size_t)n >= cap) return -1;
    *len += (size_t)n;
    return 0;
}

size_t bk_render_full(const bk_obj_t *o, char *out, size_t cap)
{
    size_t len = 0;
    if (cap == 0 || put(out, cap, &len, "@%s%s%s\n", o->name, "", "") != 0) return 0;
    for (int i = 0; i < o->n; i++) {
        const bk_attr_t *a = &o->a[i];
        if (a->deleted) continue;
        if (put(out, cap, &len, "%s:%s:%s\n", a->name, a->enc, a->val) != 0) return 0;
    }
    return len;
}

/* Returns bytes written, 0 if there is nothing new, -1 if it does not fit. */
static long render_delta(const bk_obj_t *o, uint64_t since, char *out, size_t cap)
{
    if (o->gen <= since) return 0;
    if (cap == 0) return -1;
    size_t len = 0;
    int any = 0;
    if (put(out, cap, &len, "@%s%s%s\n", o->name, "", "") != 0) return -1;
    for (int i = 0; i < o->n; i++) {
        const bk_attr_t *a = &o->a[i];
        if (a->gen <= since) continue;
        if (a->deleted) {
            if (since == 0) continue;                   /* first read: current state only */
            if (put(out, cap, &len, "-%s%s%s\n", a->name, "", "") != 0) return -1;
        } else if (put(out, cap, &len, "%s:%s:%s\n", a->name, a->enc, a->val) != 0) {
            return -1;
        }
        any = 1;
    }
    return any ? (long)len : 0;
}

size_t bk_render_delta(const bk_obj_t *o, uint64_t since, char *out, size_t cap)
{
    long n = render_delta(o, since, out, cap);
    return n > 0 ? (size_t)n : 0;
}

size_t bk_render_dir_delta(const broker_t *b, const char *dir, uint64_t *since, char *out, size_t cap)
{
    size_t len = 0;
    for (int i = 0; i < BK_MAX_OBJS; i++) {
        const bk_obj_t *o = &b->obj[i];
        if (!o->used || strcmp(o->dir, dir) != 0 || o->gen <= since[i]) continue;
        if (o->deleted) {
            if (since[i] != 0) {
                int n = snprintf(out + len, cap - len, "-@%s\n", o->name);
                if (n < 0 || len + (size_t)n >= cap) break;   /* keep it pending */
                len += (size_t)n;
            }
            since[i] = o->gen;
            continue;
        }
        long n = render_delta(o, since[i], out + len, cap - len);
        if (n < 0) break;                               /* did not fit: keep it for the next read */
        len += (size_t)n;
        since[i] = o->gen;
    }
    if (len < cap) out[len] = '\0';
    return len;
}

int bk_dir_has_changes(const broker_t *b, const char *dir, const uint64_t *since)
{
    for (int i = 0; i < BK_MAX_OBJS; i++) {
        const bk_obj_t *o = &b->obj[i];
        if (o->used && strcmp(o->dir, dir) == 0 && o->gen > since[i] && !(o->deleted && since[i] == 0)) return 1;
    }
    return 0;
}

int bk_list(const broker_t *b, const char *dir, int index, char *name, size_t cap, int *is_dir)
{
    int k = 0;
    for (int i = 0; i < b->ndirs; i++) {
        char parent[BK_PATH_MAX], base[BK_NAME_MAX];
        split_key(b->dirs[i], parent, base);
        if (strcmp(parent, dir) != 0) continue;
        if (k++ == index) {
            snprintf(name, cap, "%s", base);
            *is_dir = 1;
            return 1;
        }
    }
    for (int i = 0; i < BK_MAX_OBJS; i++) {
        const bk_obj_t *o = &b->obj[i];
        if (!o->used || o->deleted || strcmp(o->dir, dir) != 0) continue;
        if (k++ == index) {
            snprintf(name, cap, "%s", o->name);
            *is_dir = 0;
            return 1;
        }
    }
    return 0;
}
