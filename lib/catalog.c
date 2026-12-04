/* catalog.c: the catalog (spec/format.md, "The catalog"): keys from names, the folder and file records and
 * their threads, lookup by name, by ID and by path, create, remove, rename and move, readdir, each folder's
 * entry count and change counter, the volume's counts and change counter, and next_id.
 *
 * A name is Latin-1 as typed; its key holds each character's place after the fold (spec/order.md), so that keys
 * compare as bytes, and the record's case map gives the name back. */
#include <string.h>
#include "oofs_int.h"
#include "oofs_order.h"

/* The record's fields, from the end of its key */
#define R_KIND      0
#define R_FLAGS     2
#define R_ID        4
#define R_TYPE      8
#define R_CREATOR   12
#define R_CREATED   16
#define R_MODIFIED  20
#define R_ACCESSED  24
#define R_ATTRLEN   28
#define R_ATTREXT   32
#define R_FINDER    40
#define R_DATALEN   72
#define R_DATAEXT   76
#define R_ENTRIES   72
#define R_CHANGE    76
#define R_FIXED     100
/* The thread's */
#define T_KIND      0
#define T_TARGET    2
#define T_PARENT    4
#define T_NAMELEN   8
#define T_NAME      9

#define THREAD_KEY  6

/* ---- Keys and records ---- */

uint16_t oofs_case_size(uint8_t n)
{
    return (uint16_t)((((uint16_t)n + 7) / 8 + 1) & ~1u);
}

static uint16_t key_size(uint8_t n)
{
    return (uint16_t)((5u + n + 1u) & ~1u);
}

uint16_t oofs_cat_key(uint8_t *k, uint32_t parent, const uint8_t *name, uint8_t n, uint8_t *cm)
{
    uint16_t i;
    uint8_t f;

    oofs_put32le(k, parent);
    k[4] = n;
    if (cm)
        memset(cm, 0, oofs_case_size(n));
    for (i = 0; i < n; i++) {
        f = oofs_fold[name[i]];
        k[5 + i] = oofs_order[f];
        if (cm && f != name[i])
            cm[i / 8] |= (uint8_t)(1u << (i % 8));
    }
    if (!(n & 1))
        k[5 + n] = 0;
    return key_size(n);
}

uint16_t oofs_cat_record(uint8_t *r, uint32_t parent, const uint8_t *name, uint8_t n, uint16_t kind, uint32_t id,
                         uint32_t date)
{
    uint16_t K = key_size(n);
    uint8_t *d = r + K;

    memset(d, 0, R_FIXED);
    oofs_cat_key(r, parent, name, n, d + R_FIXED);
    oofs_put16le(d + R_KIND, kind);
    oofs_put32le(d + R_ID, id);
    oofs_put32le(d + R_CREATED, date);
    oofs_put32le(d + R_MODIFIED, date);
    oofs_put32le(d + R_ACCESSED, date);
    if (kind == OOFS_KIND_FOLDER)
        oofs_put32le(d + R_CHANGE, 1);
    return (uint16_t)(K + R_FIXED + oofs_case_size(n));
}

uint16_t oofs_cat_thread(uint8_t *r, uint32_t id, uint16_t target_kind, uint32_t parent, const uint8_t *kn,
                         uint8_t n)
{
    uint8_t *d = r + THREAD_KEY;
    uint16_t dl = (uint16_t)((T_NAME + n + 1u) & ~1u);

    oofs_put32le(r, id);
    r[4] = 0;
    r[5] = 0;
    oofs_put16le(d + T_KIND, OOFS_KIND_THREAD);
    oofs_put16le(d + T_TARGET, target_kind);
    oofs_put32le(d + T_PARENT, parent);
    d[T_NAMELEN] = n;
    if (n)
        memmove(d + T_NAME, kn, n);
    if (dl > T_NAME + n)
        d[T_NAME + n] = 0;
    return (uint16_t)(THREAD_KEY + dl);
}

/* A folder or file record's length and form: 0 or OOFS_ECORRUPT. */
static int record_ok(const uint8_t *r, uint16_t len)
{
    uint8_t n = r[4];
    uint16_t K = key_size(n), kind, i;

    if (len < K + 2)
        return OOFS_ECORRUPT;
    kind = oofs_get16le(r + K + R_KIND);
    if ((kind != OOFS_KIND_FOLDER && kind != OOFS_KIND_FILE) || len != K + R_FIXED + oofs_case_size(n))
        return OOFS_ECORRUPT;
    for (i = 0; i < n; i++)
        if (r[5 + i] >= OOFS_PLACE_CAPITAL_FIRST)
            return OOFS_ECORRUPT;
    return OOFS_OK;
}

static void get_extent(const uint8_t *p, struct oofs_extent *e)
{
    e->start = oofs_get32le(p);
    e->count = oofs_get32le(p + 4);
}

static int decode(const uint8_t *r, uint16_t len, struct oofs_entry *e)
{
    uint8_t n = r[4], c;
    uint16_t K = key_size(n), i;
    const uint8_t *d = r + K, *cm = d + R_FIXED;
    int err = record_ok(r, len);

    if (err)
        return err;
    e->parent = oofs_get32le(r);
    e->kind = oofs_get16le(d + R_KIND);
    e->flags = oofs_get16le(d + R_FLAGS);
    e->id = oofs_get32le(d + R_ID);
    memcpy(e->type, d + R_TYPE, 4);
    memcpy(e->creator, d + R_CREATOR, 4);
    e->created = oofs_get32le(d + R_CREATED);
    e->modified = oofs_get32le(d + R_MODIFIED);
    e->accessed = oofs_get32le(d + R_ACCESSED);
    e->attr_length = oofs_get32le(d + R_ATTRLEN);
    get_extent(d + R_ATTREXT, &e->attr_extent);
    memcpy(e->finder, d + R_FINDER, 32);
    e->data_length = e->entries = e->change = 0;
    memset(e->data_extents, 0, sizeof e->data_extents);
    if (e->kind == OOFS_KIND_FILE) {
        e->data_length = oofs_get32le(d + R_DATALEN);
        for (i = 0; i < 3; i++)
            get_extent(d + R_DATAEXT + 8 * i, &e->data_extents[i]);
    } else {
        e->entries = oofs_get32le(d + R_ENTRIES);
        e->change = oofs_get32le(d + R_CHANGE);
    }
    e->name_length = n;
    for (i = 0; i < n; i++) {
        c = oofs_unorder[r[5 + i]];
        e->name[i] = (cm[i / 8] >> (i % 8)) & 1 ? oofs_upper[c] : c;
    }
    return OOFS_OK;
}

/* ---- Reading ---- */

static int mounted(struct oofs *v)
{
    return v->mounted ? OOFS_OK : OOFS_EBUSY;
}

static int writable(struct oofs *v)
{
    if (!v->mounted)
        return OOFS_EBUSY;
    return v->mounted == 2 ? OOFS_OK : OOFS_EROFS;
}

/* id's thread: its target's kind in *kind, and its target's key, (parent, name), left in v->key. */
static int thread_get(struct oofs *v, uint32_t id, uint16_t *kind)
{
    uint8_t *r, *d, n;
    uint16_t len, i;
    int err;

    if (id == OOFS_ID_NONE)
        return OOFS_ENOENT;             /* (0, empty) is the root folder's key, not a thread's */
    oofs_put32le(v->key, id);
    v->key[4] = 0;
    v->key[5] = 0;
    err = oofs_bt_search(v, &v->cat, v->key, v->node, &r, &len);
    if (err)
        return err;
    d = r + THREAD_KEY;
    if (len < THREAD_KEY + T_NAME + 1 || oofs_get16le(d + T_KIND) != OOFS_KIND_THREAD)
        return OOFS_ECORRUPT;
    n = d[T_NAMELEN];
    *kind = oofs_get16le(d + T_TARGET);
    if (len != THREAD_KEY + ((T_NAME + n + 1u) & ~1u)
        || (*kind != OOFS_KIND_FOLDER && *kind != OOFS_KIND_FILE))
        return OOFS_ECORRUPT;
    for (i = 0; i < n; i++)
        if (d[T_NAME + i] >= OOFS_PLACE_CAPITAL_FIRST)
            return OOFS_ECORRUPT;
    oofs_put32le(v->key, oofs_get32le(d + T_PARENT));
    v->key[4] = n;
    memcpy(v->key + 5, d + T_NAME, n);
    if (!(n & 1))
        v->key[5 + n] = 0;
    return OOFS_OK;
}

/* The record whose key is in v->key, decoded into e (if not 0); its id must be id (if not 0). */
static int record_get(struct oofs *v, uint32_t id, struct oofs_entry *e)
{
    uint8_t *r;
    uint16_t len;
    int err = oofs_bt_search(v, &v->cat, v->key, v->node, &r, &len);

    if (err)
        return err == OOFS_ENOENT && id ? OOFS_ECORRUPT : err;     /* a thread leads to no record */
    err = record_ok(r, len);
    if (err)
        return err;
    if (id && oofs_get32le(r + key_size(r[4]) + R_ID) != id)
        return OOFS_ECORRUPT;
    return e ? decode(r, len, e) : OOFS_OK;
}

int oofs_cat_find(struct oofs *v, uint32_t id, uint8_t **rec, uint8_t **data)
{
    uint16_t kind, len;
    int err = thread_get(v, id, &kind);

    if (!err)
        err = record_get(v, id, 0);
    if (err)
        return err;
    *rec = oofs_nd_rec(v->node, OOFS_NSIZE(v), v->path[0].idx);
    len = oofs_nd_len(v->node, OOFS_NSIZE(v), v->path[0].idx);
    *data = *rec + key_size((*rec)[4]);
    (void)len;
    return oofs_get16le(*data + R_KIND) == kind ? OOFS_OK : OOFS_ECORRUPT;
}

int oofs_lookup(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len, struct oofs_entry *e)
{
    int err = mounted(v);

    if (err)
        return err;
    if (oofs_name_check(name, len, OOFS_NAME_MAX))
        return OOFS_ENAME;
    oofs_cat_key(v->key, parent, name, (uint8_t)len, 0);
    return record_get(v, 0, e);
}

int oofs_get(struct oofs *v, uint32_t id, struct oofs_entry *e)
{
    uint16_t kind;
    int err = mounted(v);

    if (err)
        return err;
    if (id == OOFS_ID_NONE)
        return OOFS_ENOENT;
    err = thread_get(v, id, &kind);
    if (!err)
        err = record_get(v, id, e);
    if (!err && e->kind != kind)
        err = OOFS_ECORRUPT;
    return err;
}

int oofs_resolve(struct oofs *v, const uint8_t *path, uint16_t len, struct oofs_entry *e)
{
    uint32_t cur = OOFS_ID_ROOT;
    uint16_t i = 0, j, kind = OOFS_KIND_FOLDER;
    int err = mounted(v);

    if (err)
        return err;
    for (;;) {
        while (i < len && path[i] == '/')
            i++;
        if (i == len)
            return oofs_get(v, cur, e);
        for (j = i; j < len && path[j] != '/'; j++)
            ;
        if (kind != OOFS_KIND_FOLDER)
            return OOFS_ENOTDIR;
        if (j - i == 1 && path[i] == '.') {
            /* this folder */
        } else if (j - i == 2 && path[i] == '.' && path[i + 1] == '.') {
            if (cur != OOFS_ID_ROOT) {
                err = thread_get(v, cur, &kind);
                if (err)
                    return err;
                cur = oofs_get32le(v->key);
                kind = OOFS_KIND_FOLDER;
                if (cur == OOFS_ID_NONE)
                    return OOFS_ECORRUPT;
            }
        } else {
            err = oofs_lookup(v, cur, path + i, (uint16_t)(j - i), e);
            if (err)
                return err;
            cur = e->id;
            kind = e->kind;
        }
        i = j;
    }
}

int oofs_readdir(struct oofs *v, uint32_t folder, const struct oofs_entry *after, struct oofs_entry *e)
{
    uint8_t *r;
    uint16_t len, kind;
    int err = mounted(v);

    if (err)
        return err;
    if (!after) {
        err = thread_get(v, folder, &kind);
        if (err)
            return err;
        if (kind != OOFS_KIND_FOLDER)
            return OOFS_ENOTDIR;
        oofs_put32le(v->key, folder);
        v->key[4] = 0;
        v->key[5] = 0;
    } else {
        if (oofs_name_check(after->name, after->name_length, OOFS_NAME_MAX))
            return OOFS_ENAME;
        oofs_cat_key(v->key, folder, after->name, after->name_length, 0);
    }
    err = oofs_bt_next(v, &v->cat, v->key, v->node, &r, &len);
    if (err)
        return err;
    if (oofs_get32le(r) != folder || r[4] == 0)
        return OOFS_ENOENT;
    return decode(r, len, e);
}

/* ---- Changing ---- */

/* Folder id's record: entries += delta, change up by one, and modified now unless now is ~0. */
static int folder_touch(struct oofs *v, uint32_t id, int delta, uint32_t now)
{
    uint8_t *r, *d;
    uint16_t len, kind;
    uint32_t entries;
    int err = thread_get(v, id, &kind);

    if (err)
        return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
    err = oofs_bt_search(v, &v->cat, v->key, v->node, &r, &len);
    if (!err)
        err = record_ok(r, len);
    if (err)
        return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
    d = r + key_size(r[4]);
    if (kind != OOFS_KIND_FOLDER || oofs_get16le(d + R_KIND) != OOFS_KIND_FOLDER || oofs_get32le(d + R_ID) != id)
        return OOFS_ECORRUPT;
    entries = oofs_get32le(d + R_ENTRIES);
    if ((delta < 0 && entries == 0) || (delta > 0 && entries == 0xFFFFFFFFUL))
        return OOFS_ECORRUPT;
    oofs_put32le(d + R_ENTRIES, entries + (uint32_t)(int32_t)delta);
    oofs_put32le(d + R_CHANGE, oofs_get32le(d + R_CHANGE) + 1);
    if (now != 0xFFFFFFFFUL)
        oofs_put32le(d + R_MODIFIED, now);
    return oofs_node_write(v, &v->cat, v->path[0].node, v->node);
}

int oofs_cat_bump(struct oofs *v, uint32_t id)
{
    return folder_touch(v, id, 0, 0xFFFFFFFFUL);
}

/* The volume changed. */
static void volume_touch(struct oofs *v, uint32_t now)
{
    v->hdr.change++;
    v->hdr.modified = now;
    v->hdr_dirty = 1;
}

/* Parent must be a folder: OOFS_ENOENT, OOFS_ENOTDIR or 0. */
static int folder_ok(struct oofs *v, uint32_t parent)
{
    uint16_t kind;
    int err = thread_get(v, parent, &kind);

    if (err)
        return err;
    return kind == OOFS_KIND_FOLDER ? OOFS_OK : OOFS_ENOTDIR;
}

static int create_body(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len, uint16_t kind,
                struct oofs_entry *e)
{
    uint8_t *r;
    uint16_t rl, K;
    uint32_t id, now;
    int err = writable(v);

    if (err)
        return err;
    if (kind != OOFS_KIND_FOLDER && kind != OOFS_KIND_FILE)
        return OOFS_EINVAL;
    if (oofs_name_check(name, len, OOFS_NAME_MAX))
        return OOFS_ENAME;
    err = folder_ok(v, parent);
    if (err)
        return err;
    oofs_cat_key(v->key, parent, name, (uint8_t)len, 0);
    err = oofs_bt_search(v, &v->cat, v->key, v->node, &r, &rl);
    if (err != OOFS_ENOENT)
        return err ? err : OOFS_EEXIST;
    if (v->hdr.next_id == 0xFFFFFFFFUL)
        return OOFS_ENOSPC;                 /* IDs are never given twice (format.md, point 9) */
    if ((kind == OOFS_KIND_FILE ? v->hdr.file_count : v->hdr.folder_count) == 0xFFFFFFFFUL)
        return OOFS_ENOSPC;
    /* two inserts, each at most a split at every height and a new root */
    err = oofs_tree_reserve(v, &v->cat, 2UL * v->cat.depth + 3);
    if (err)
        return err;
    id = v->hdr.next_id;
    now = oofs_now(v);

    rl = oofs_cat_record(v->crec, parent, name, (uint8_t)len, kind, id, now);
    if (e)
        decode(v->crec, rl, e);
    err = oofs_bt_insert(v, &v->cat, v->crec, rl);
    if (err)
        return err;
    v->hdr.next_id++;
    v->hdr_dirty = 1;
    K = key_size((uint8_t)len);
    memcpy(v->key, v->crec, K);             /* the key's places, for the thread */
    rl = oofs_cat_thread(v->crec, id, kind, parent, v->key + 5, (uint8_t)len);
    err = oofs_bt_insert(v, &v->cat, v->crec, rl);
    if (!err)
        err = folder_touch(v, parent, 1, now);
    if (err)
        return err;
    if (kind == OOFS_KIND_FILE)
        v->hdr.file_count++;
    else
        v->hdr.folder_count++;
    volume_touch(v, now);
    return OOFS_OK;
}

static int remove_body(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len)
{
    uint8_t *r, *d;
    uint16_t rl, kind;
    uint32_t id, now;
    int err = writable(v);

    if (err)
        return err;
    if (oofs_name_check(name, len, OOFS_NAME_MAX))
        return OOFS_ENAME;
    oofs_cat_key(v->key, parent, name, (uint8_t)len, 0);
    err = oofs_bt_search(v, &v->cat, v->key, v->node, &r, &rl);
    if (!err)
        err = record_ok(r, rl);
    if (err)
        return err;
    d = r + key_size(r[4]);
    kind = oofs_get16le(d + R_KIND);
    id = oofs_get32le(d + R_ID);
    if (kind == OOFS_KIND_FOLDER && oofs_get32le(d + R_ENTRIES))
        return OOFS_ENOTEMPTY;
    memcpy(v->crec, d, R_FIXED);            /* its streams, freed once it is gone */
    now = oofs_now(v);
    err = oofs_bt_delete(v, &v->cat, v->key);
    if (err)
        return err;
    oofs_put32le(v->key, id);
    v->key[4] = 0;
    v->key[5] = 0;
    err = oofs_bt_delete(v, &v->cat, v->key);
    if (!err)
        err = folder_touch(v, parent, -1, now);
    if (err)
        return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
    if (kind == OOFS_KIND_FILE)
        v->hdr.file_count--;
    else
        v->hdr.folder_count--;
    volume_touch(v, now);
    return oofs_free_streams(v, id, kind, v->crec);
}

static int rename_body(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len,
                uint32_t new_parent, const uint8_t *new_name, uint16_t new_len)
{
    uint8_t *r, *d, n = (uint8_t)new_len;
    uint16_t rl, kind, K = key_size((uint8_t)new_len), C = oofs_case_size((uint8_t)new_len), pk;
    uint32_t id, x, steps = 0, now;
    int err = writable(v);

    if (err)
        return err;
    if (oofs_name_check(name, len, OOFS_NAME_MAX) || oofs_name_check(new_name, new_len, OOFS_NAME_MAX))
        return OOFS_ENAME;
    oofs_cat_key(v->key, parent, name, (uint8_t)len, 0);
    err = oofs_bt_search(v, &v->cat, v->key, v->node, &r, &rl);
    if (!err)
        err = record_ok(r, rl);
    if (err)
        return err;
    d = r + key_size(r[4]);
    kind = oofs_get16le(d + R_KIND);
    id = oofs_get32le(d + R_ID);
    /* the new record in crec: the new key and case map, the old fields */
    oofs_cat_key(v->crec, new_parent, new_name, n, v->crec + K + R_FIXED);
    memcpy(v->crec + K, d, R_FIXED);
    rl = (uint16_t)(K + R_FIXED + C);

    err = folder_ok(v, new_parent);
    if (err)
        return err;
    if (kind == OOFS_KIND_FOLDER) {
        /* not into itself: no folder on the new parent's path to the root is this one */
        for (x = new_parent; x != OOFS_ID_ROOT; x = oofs_get32le(v->key)) {
            if (x == id)
                return OOFS_EINVAL;
            if (++steps > v->cat.records)
                return OOFS_ECORRUPT;
            err = thread_get(v, x, &pk);
            if (err)
                return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
        }
    }
    now = oofs_now(v);
    oofs_cat_key(v->key, parent, name, (uint8_t)len, 0);
    if (oofs_key_cmp(&v->cat, v->key, v->crec) == 0) {
        /* the same key: a change of case, or none */
        err = oofs_bt_search(v, &v->cat, v->key, v->node, &r, &rl);
        if (err)
            return err;
        if (!memcmp(r + K + R_FIXED, v->crec + K + R_FIXED, C))
            return OOFS_OK;
        memcpy(r + K + R_FIXED, v->crec + K + R_FIXED, C);
        err = oofs_node_write(v, &v->cat, v->path[0].node, v->node);
        if (!err)
            err = folder_touch(v, parent, 0, now);
        if (!err)
            volume_touch(v, now);
        return err;
    }
    err = oofs_bt_search(v, &v->cat, v->crec, v->node, &r, &pk);
    if (err != OOFS_ENOENT)
        return err ? err : OOFS_EEXIST;
    /* a delete, an insert and the thread's replacement */
    err = oofs_tree_reserve(v, &v->cat, 3UL * v->cat.depth + 6);
    if (err)
        return err;
    oofs_cat_key(v->key, parent, name, (uint8_t)len, 0);
    err = oofs_bt_delete(v, &v->cat, v->key);
    if (!err)
        err = oofs_bt_insert(v, &v->cat, v->crec, rl);
    if (err)
        return err;
    memcpy(v->key, v->crec, K);
    rl = oofs_cat_thread(v->crec, id, kind, new_parent, v->key + 5, n);
    err = oofs_bt_replace(v, &v->cat, v->crec, rl);
    if (!err && parent == new_parent) {
        err = folder_touch(v, parent, 0, now);
    } else if (!err) {
        err = folder_touch(v, parent, -1, now);
        if (!err)
            err = folder_touch(v, new_parent, 1, now);
    }
    if (err)
        return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
    volume_touch(v, now);
    return OOFS_OK;
}

/* ---- Metadata ---- */

static int date_ok(uint32_t d)
{
    return d == 0 || oofs_date_valid(d);
}

/* Set the 4 bytes at p from src if which has bit; 1 if they changed. */
static uint8_t put4(uint8_t *p, const uint8_t *src, uint8_t which, uint8_t bit)
{
    if (!(which & bit) || !memcmp(p, src, 4))
        return 0;
    memcpy(p, src, 4);
    return 1;
}

static uint8_t put_date(uint8_t *p, uint32_t d, uint8_t which, uint8_t bit)
{
    if (!(which & bit) || oofs_get32le(p) == d)
        return 0;
    oofs_put32le(p, d);
    return 1;
}

/* The record in v->node at v->path[0] changed (any), in a field a listing shows (listed): written, and for a
 * listed field the parent folder's change counter and the volume's moved. */
static int set_done(struct oofs *v, uint32_t parent, uint8_t any, uint8_t listed)
{
    int err;

    if (!any)
        return OOFS_OK;
    err = oofs_node_write(v, &v->cat, v->path[0].node, v->node);
    if (err || !listed)
        return err;
    if (parent) {
        err = oofs_cat_bump(v, parent);
        if (err)
            return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
    }
    volume_touch(v, oofs_now(v));
    return OOFS_OK;
}

static int set_body(struct oofs *v, uint32_t id, uint8_t which, const struct oofs_entry *e)
{
    static const uint8_t icon[4] = { 'I', 'C', 'O', 'N' };
    uint8_t *r, *d, listed = 0, any;
    uint8_t b[4];
    uint32_t parent, len;
    int err = writable(v);

    if (err)
        return err;
    if ((which & OOFS_SET_FLAGS) && (e->flags & ~OOFS_FL_KNOWN))
        return OOFS_EINVAL;
    if ((which & OOFS_SET_FLAGS) && (e->flags & OOFS_FL_CUSTOM_ICON)) {
        /* CUSTOM_ICON only while the attribute stream holds the icon (point 43) */
        err = oofs_attr_get(v, id, icon, 0, 0, &len);
        if (err)
            return err == OOFS_ENOENT ? OOFS_EINVAL : err;
    }
    if (((which & OOFS_SET_CREATED) && !date_ok(e->created))
        || ((which & OOFS_SET_MODIFIED) && !date_ok(e->modified))
        || ((which & OOFS_SET_ACCESSED) && !date_ok(e->accessed)))
        return OOFS_ERANGE;
    err = oofs_cat_find(v, id, &r, &d);
    if (err)
        return err;
    if ((which & OOFS_SET_FLAGS) && (e->flags & OOFS_FL_BUNDLE)
        && oofs_get16le(d + R_KIND) != OOFS_KIND_FOLDER)
        return OOFS_EINVAL;
    parent = oofs_get32le(r);
    if ((which & OOFS_SET_FLAGS) && oofs_get16le(d + R_FLAGS) != e->flags) {
        oofs_put16le(d + R_FLAGS, e->flags);
        listed = 1;
    }
    listed |= put_date(d + R_CREATED, e->created, which, OOFS_SET_CREATED);
    listed |= put_date(d + R_MODIFIED, e->modified, which, OOFS_SET_MODIFIED);
    listed |= put4(d + R_TYPE, e->type, which, OOFS_SET_TYPE);
    listed |= put4(d + R_CREATOR, e->creator, which, OOFS_SET_CREATOR);
    if ((which & OOFS_SET_FINDER) && memcmp(d + R_FINDER, e->finder, 32)) {
        memcpy(d + R_FINDER, e->finder, 32);
        listed = 1;
    }
    oofs_put32le(b, e->accessed);
    any = (uint8_t)(listed | put4(d + R_ACCESSED, b, which, OOFS_SET_ACCESSED));
    return set_done(v, parent, any, listed);
}

int oofs_cat_set_codes(struct oofs *v, uint32_t id, const uint8_t *type, const uint8_t *creator)
{
    uint8_t *r, *d, listed;
    int err = writable(v);

    if (!err)
        err = oofs_cat_find(v, id, &r, &d);
    if (err)
        return err;
    listed = (uint8_t)(put4(d + R_TYPE, type, type ? 1 : 0, 1) | put4(d + R_CREATOR, creator, creator ? 1 : 0, 1));
    return set_done(v, oofs_get32le(r), listed, listed);
}

/* ---- Each a transaction (log.c) ---- */

int oofs_create(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len, uint16_t kind,
                struct oofs_entry *e)
{
    int err;

    OOFS_TX(v, err, create_body(v, parent, name, len, kind, e), err == 0);
    return err;
}

int oofs_remove(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len)
{
    int err;

    OOFS_TX(v, err, remove_body(v, parent, name, len), err == 0);
    return err;
}

int oofs_rename(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len,
                uint32_t new_parent, const uint8_t *new_name, uint16_t new_len)
{
    int err;

    OOFS_TX(v, err, rename_body(v, parent, name, len, new_parent, new_name, new_len), err == 0);
    return err;
}

int oofs_set(struct oofs *v, uint32_t id, uint8_t which, const struct oofs_entry *e)
{
    int err;

    OOFS_TX(v, err, set_body(v, id, which, e), err == 0);
    return err;
}
