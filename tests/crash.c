/* crash.c: the power-cut harness (F6; oodos's design record, "How it is tested": "a block device that records
 * every write, then mounts each prefix of the record (and, within a barrier, reorderings) and checks it").
 *
 * A seeded sequence of operations (the model test's: create, mkdir, write, truncate, rename, remove, rmdir, the
 * attribute stream's items, types and flags, sync; and the FUSE driver's two-call operations, a create with its
 * type and a rename over an existing file) runs against liboofs on a recording block device: every write is kept,
 * its sectors and where it falls among the barriers. A snapshot of the whole volume is taken through the library
 * after each operation (every entry's fields, its data and its items, the volume's counts). Then, for each cut
 * point (every write of a short sequence, a sample of a long one), the power is cut:
 *
 *   in order      the writes before the cut are on the disk, and the write at the cut is torn: none of it, a prefix
 *                 of its sectors, or any subset of them (a card writes the sectors of a block in any order);
 *   reordered     the writes before the last barrier are on the disk, and of those after it, up to and including the
 *                 one at the cut, any subset of their sectors (a device's cache reorders writes between barriers).
 *
 * and the disk is checked:
 *
 *   1. fsck.oofs, read-only, on the disk as the cut left it: what it finds, sorted into what a crash may leave
 *      (CLEAN clear, a stale free count, blocks marked in use that nothing owns, overflow records nobody owns) and
 *      what it may not;
 *   2. the volume mounts (read-write: the mount does what a crash needs);
 *   3. the volume's contents, read through the library, are the snapshot of a state the durability promise allows:
 *      in order, the state before the operation in flight or after it; reordered, the state after any operation
 *      from the last one the barrier made durable to the one in flight. Data written over bytes a file already had
 *      is not ordered with the metadata (as in most file systems): a byte so written may hold the new value even in
 *      a state from before its operation;
 *   4. unmounted, fsck finds only what a crash may leave; fsck -y then leaves the volume clean, and its contents
 *      as they were at step 3.
 *
 * A finding is counted against the operation in flight at the cut. The report gives, for each operation, the cuts
 * made and how many broke each rule, and the writes and barriers the operation made (the cost of ordering).
 *
 *   crash [-s seed] [-r runs] [-n ops] [-c cuts] [-S] [-w] [-k write] [-v]
 *     -n ops     operations a run (default 40); each run's cut points are all its writes, or -c of them chosen at
 *                random when there are more (default 0: all)
 *     -r runs    runs, seeds seed, seed + 1, ... (default 4); block and node sizes go round with the seed
 *     -S         oofs_sync after every operation, as part of it (to tell the order of an operation's own writes
 *                from what a sync would have made durable)
 *     -w         list every write a run records, with the barriers between
 *     -k write   save the reordered cut at that write to crash-cut.img, to look at
 *     -v         every finding, not only the first few
 * Exit 0 when no cut broke a rule, 1 when one did, 2 for a usage or setup error. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "oofs.h"
#include "oofs_host.h"

#define SECTORS     8192u       /* a 4 MiB volume */
#define MAXOPS      4000

/* ---- the recording device ---- */

struct wr { uint32_t lba, count; size_t at; };

static struct {
    struct oofs_dev dev;
    uint8_t *img;               /* what the library reads: every write so far */
    struct wr *w;               /* the writes recorded */
    size_t nw, capw;
    uint8_t *pool;              /* their sectors */
    size_t npool, cappool;
    size_t *bar;                /* each barrier: the number of writes recorded before it */
    size_t nbar, capbar;
    int recording;
    unsigned long sectors_written, calls, barriers;
} R;

static void *grow(void *p, size_t *cap, size_t need, size_t unit)
{
    size_t c = *cap ? *cap : 64;

    if (need <= *cap)
        return p;
    while (c < need)
        c *= 2;
    p = realloc(p, c * unit);
    if (!p) {
        fprintf(stderr, "crash: out of memory\n");
        exit(2);
    }
    *cap = c;
    return p;
}

static int r_read(void *user, uint32_t lba, uint32_t count, void *buf)
{
    (void)user;
    if (lba > SECTORS || count > SECTORS - lba)
        return OOFS_EIO;
    memcpy(buf, R.img + (size_t)lba * OOFS_SECTOR, (size_t)count * OOFS_SECTOR);
    return OOFS_OK;
}

static int r_write(void *user, uint32_t lba, uint32_t count, const void *buf)
{
    size_t bytes = (size_t)count * OOFS_SECTOR;

    (void)user;
    if (lba > SECTORS || count > SECTORS - lba)
        return OOFS_EIO;
    memcpy(R.img + (size_t)lba * OOFS_SECTOR, buf, bytes);
    R.sectors_written += count;
    R.calls++;
    if (!R.recording)
        return OOFS_OK;
    R.w = grow(R.w, &R.capw, R.nw + 1, sizeof *R.w);
    R.pool = grow(R.pool, &R.cappool, R.npool + bytes, 1);
    R.w[R.nw].lba = lba;
    R.w[R.nw].count = count;
    R.w[R.nw].at = R.npool;
    memcpy(R.pool + R.npool, buf, bytes);
    R.npool += bytes;
    R.nw++;
    return OOFS_OK;
}

static int r_barrier(void *user)
{
    (void)user;
    R.barriers++;
    if (R.recording && (!R.nbar || R.bar[R.nbar - 1] != R.nw)) {
        R.bar = grow(R.bar, &R.capbar, R.nbar + 1, sizeof *R.bar);
        R.bar[R.nbar++] = R.nw;
    }
    return OOFS_OK;
}

/* A plain device over a buffer, for the disk a cut leaves. */
static uint8_t *cut_img;

static int c_read(void *user, uint32_t lba, uint32_t count, void *buf)
{
    (void)user;
    if (lba > SECTORS || count > SECTORS - lba)
        return OOFS_EIO;
    memcpy(buf, cut_img + (size_t)lba * OOFS_SECTOR, (size_t)count * OOFS_SECTOR);
    return OOFS_OK;
}

static int c_write(void *user, uint32_t lba, uint32_t count, const void *buf)
{
    (void)user;
    if (lba > SECTORS || count > SECTORS - lba)
        return OOFS_EIO;
    memcpy(cut_img + (size_t)lba * OOFS_SECTOR, buf, (size_t)count * OOFS_SECTOR);
    return OOFS_OK;
}

static int c_barrier(void *user)
{
    (void)user;
    return OOFS_OK;
}

static struct oofs_dev cdev = { 0, c_read, c_write, c_barrier, SECTORS };

/* ---- blobs: data and items, kept once however many snapshots hold them ---- */

struct blob {
    uint64_t h;
    uint32_t len;
    uint8_t *b;
    struct blob *next;
};

#define BLOB_HASH 4096
static struct blob *blobs[BLOB_HASH];

static uint64_t fnv(const uint8_t *p, uint32_t n)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    uint32_t i;

    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static struct blob *intern(const uint8_t *p, uint32_t n)
{
    uint64_t h = fnv(p, n);
    struct blob *b;

    for (b = blobs[h % BLOB_HASH]; b; b = b->next)
        if (b->h == h && b->len == n && !memcmp(b->b, p, n))
            return b;
    b = malloc(sizeof *b);
    if (!b || !(b->b = malloc(n ? n : 1))) {
        fprintf(stderr, "crash: out of memory\n");
        exit(2);
    }
    memcpy(b->b, p, n);
    b->h = h;
    b->len = n;
    b->next = blobs[h % BLOB_HASH];
    blobs[h % BLOB_HASH] = b;
    return b;
}

static void blobs_free(void)
{
    struct blob *b, *n;
    int i;

    for (i = 0; i < BLOB_HASH; i++) {
        for (b = blobs[i]; b; b = n) {
            n = b->next;
            free(b->b);
            free(b);
        }
        blobs[i] = 0;
    }
}

/* ---- snapshots ---- */

struct sent {
    uint32_t id, parent, entries, change, created, modified;
    uint16_t kind, flags;
    uint8_t  type[4], creator[4], finder[32];
    uint8_t  n, name[OOFS_NAME_MAX];
    struct blob *data, *items;
};

struct snap {
    int n;
    struct sent *e;             /* sorted by ID */
    uint32_t next_id, change, files, folders;
};

static uint8_t buf[1 << 20], buf2[1 << 20];

static int by_id(const void *a, const void *b)
{
    uint32_t x = ((const struct sent *)a)->id, y = ((const struct sent *)b)->id;
    return x < y ? -1 : x > y;
}

static void fill(struct sent *s, const struct oofs_entry *e)
{
    memset(s, 0, sizeof *s);
    s->id = e->id;
    s->parent = e->parent;
    s->entries = e->entries;
    s->change = e->change;
    s->created = e->created;
    s->modified = e->modified;
    s->kind = e->kind;
    s->flags = e->flags;
    memcpy(s->type, e->type, 4);
    memcpy(s->creator, e->creator, 4);
    memcpy(s->finder, e->finder, 32);
    s->n = e->name_length;
    memcpy(s->name, e->name, e->name_length);
}

/* The whole volume through the library: 0, or the library's error. */
static int snap_take(struct oofs *v, struct snap *s)
{
    static struct oofs_entry e;
    static uint32_t queue[MAXOPS + 16];
    struct oofs_file f;
    uint32_t got, len, pos, q = 0, nq = 0;
    uint8_t tag[4], prev[4];
    int cap = 64, err, i;

    memset(s, 0, sizeof *s);
    s->e = malloc((size_t)cap * sizeof *s->e);
    if (!s->e)
        exit(2);
    err = oofs_get(v, OOFS_ID_ROOT, &e);
    if (err)
        return err;
    fill(&s->e[s->n++], &e);
    queue[nq++] = OOFS_ID_ROOT;
    while (q < nq) {
        uint32_t folder = queue[q++];
        err = oofs_readdir(v, folder, 0, &e);
        while (!err) {
            if (s->n == cap) {
                cap *= 2;
                s->e = realloc(s->e, (size_t)cap * sizeof *s->e);
                if (!s->e)
                    exit(2);
            }
            fill(&s->e[s->n++], &e);
            if (e.kind == OOFS_KIND_FOLDER && nq < MAXOPS + 16)
                queue[nq++] = e.id;
            err = oofs_readdir(v, folder, &e, &e);
        }
        if (err != OOFS_ENOENT)
            return err;
    }
    for (i = 0; i < s->n; i++) {
        struct sent *x = &s->e[i];
        if (x->kind == OOFS_KIND_FILE) {
            err = oofs_open(v, x->id, &f);
            if (err)
                return err;
            if (f.length > sizeof buf)
                return OOFS_EFBIG;
            err = f.length ? oofs_read(v, &f, 0, buf, f.length, &got) : 0;
            if (err)
                return err;
            if (f.length && got != f.length)
                return OOFS_EIO;
            x->data = intern(buf, f.length);
        }
        /* the items: each tag, its length and its value, in order */
        pos = 0;
        err = oofs_attr_next(v, x->id, 0, tag, &len);
        while (!err) {
            if (pos + 8 + len > sizeof buf2)
                return OOFS_EFBIG;
            memcpy(buf2 + pos, tag, 4);
            memcpy(buf2 + pos + 4, &len, 4);
            err = oofs_attr_get(v, x->id, tag, buf2 + pos + 8, len, &got);
            if (err)
                return err;
            pos += 8 + len;
            memcpy(prev, tag, 4);
            err = oofs_attr_next(v, x->id, prev, tag, &len);
        }
        if (err != OOFS_ENOENT)
            return err;
        x->items = pos ? intern(buf2, pos) : 0;
    }
    qsort(s->e, (size_t)s->n, sizeof *s->e, by_id);
    s->next_id = v->hdr.next_id;
    s->change = v->hdr.change;
    s->files = v->hdr.file_count;
    s->folders = v->hdr.folder_count;
    return OOFS_OK;
}

static void snap_free(struct snap *s)
{
    free(s->e);
    s->e = 0;
    s->n = 0;
}

static struct sent *snap_find(const struct snap *s, uint32_t id)
{
    struct sent key;

    key.id = id;
    return bsearch(&key, s->e, (size_t)s->n, sizeof *s->e, by_id);
}

/* ---- the operations ---- */

enum {
    O_CREATE, O_MKDIR, O_FCREATE, O_APPEND, O_OVERWRITE, O_GAP, O_SHRINK, O_GROW, O_RENAME, O_MOVE, O_REPLACE,
    O_REMOVE, O_RMDIR, O_ASET, O_AREMOVE, O_SET, O_SYNC, O_NTYPES
};
static const char *const OPNAME[O_NTYPES] = {
    "create", "mkdir", "create+type (FUSE)", "write: append", "write: overwrite", "write: past the end",
    "truncate: shrink", "truncate: grow", "rename", "rename: move", "rename: over a file (FUSE)", "remove",
    "rmdir", "item set", "item remove", "set flags, type", "sync"
};

struct op {
    int type, err;
    uint32_t id, off, len;      /* a write's file and bytes (data overwritten in place may land early) */
    struct blob *data;
    size_t ws, we;              /* its writes: ws to we - 1 */
    unsigned long calls, sectors, barriers;
    struct snap after;
};

static struct op ops[MAXOPS + 1];   /* ops[0]: the volume before the first */
static int nops;
static uint64_t rng;

static uint32_t rnd(uint32_t n)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return n ? (uint32_t)((rng * 2685821657736338717ULL) >> 33) % n : 0;
}

/* A name: short, or long (so that 2 KiB nodes split and merge), unique enough with its random tail. */
static uint16_t gen_name(uint8_t *s, int ext)
{
    static const char alpha[] = "abcdefghijklmnopqrstuvwxyzABCDEF0123456789";
    static const char *const exts[] = { ".TXT", ".com", ".sid", ".bin", "" };
    uint16_t n = rnd(4) == 0 ? (uint16_t)(100 + rnd(140)) : (uint16_t)(3 + rnd(10)), i;
    const char *x = ext ? exts[rnd(5)] : "";

    for (i = 0; i < n; i++)
        s[i] = (uint8_t)alpha[rnd(sizeof alpha - 1)];
    memcpy(s + n, x, strlen(x));
    return (uint16_t)(n + strlen(x));
}

/* A random entry of the latest snapshot: kind 0 any but the root, else that kind (the root among folders). */
static struct sent *pick(const struct snap *s, uint16_t kind, int root_ok)
{
    int i, tries;

    for (tries = 0; tries < 40; tries++) {
        i = (int)rnd((uint32_t)s->n);
        if ((kind == 0 || s->e[i].kind == kind) && (root_ok || s->e[i].id != OOFS_ID_ROOT))
            return &s->e[i];
    }
    return 0;
}

static int inside(const struct snap *s, uint32_t id, uint32_t anc)
{
    struct sent *x;
    int steps = 0;

    while (id && steps++ < 10000) {
        if (id == anc)
            return 1;
        if (id == OOFS_ID_ROOT || !(x = snap_find(s, id)))
            return 0;
        id = x->parent;
    }
    return 0;
}

static uint8_t data[1 << 16];

/* One operation of the given type against v, chosen from snapshot s. Returns its type (or -1: none chosen). */
static int op_run(struct oofs *v, const struct snap *s, int type, struct op *o)
{
    static struct oofs_entry e;
    struct oofs_file f;
    struct sent *x, *p;
    uint8_t name[300], tag[4];
    uint16_t n;
    uint32_t done, k;
    int err = 0;

    o->id = 0;
    o->data = 0;
    switch (type) {
    case O_CREATE:
    case O_MKDIR:
    case O_FCREATE:
        p = pick(s, OOFS_KIND_FOLDER, 1);
        if (!p || s->n > 400)
            return -1;
        n = gen_name(name, type != O_MKDIR);
        if (type == O_FCREATE)
            oofs_begin(v);              /* oofs-fuse's create: the record, then its type, as one */
        err = oofs_create(v, p->id, name, n, type == O_MKDIR ? OOFS_KIND_FOLDER : OOFS_KIND_FILE, &e);
        if (!err && type == O_FCREATE)
            err = oofs_type_arrived(v, e.id);
        if (type == O_FCREATE)
            err = oofs_end(v, err);
        break;
    case O_APPEND:
    case O_OVERWRITE:
    case O_GAP:
        x = pick(s, OOFS_KIND_FILE, 0);
        if (!x)
            return -1;
        o->len = 1 + (rnd(4) ? rnd(1500) : rnd(9000));
        if (x->data->len + o->len + 12000 > 160000)
            return -1;
        o->off = type == O_APPEND ? x->data->len
               : type == O_OVERWRITE ? (x->data->len ? rnd(x->data->len) : 0)
               : x->data->len + 1 + rnd(3000);
        for (k = 0; k < o->len; k++)
            data[k] = (uint8_t)(rnd(256));
        o->id = x->id;
        o->data = intern(data, o->len);
        err = oofs_open(v, x->id, &f);
        if (!err)
            err = oofs_write(v, &f, o->off, data, o->len, &done);
        break;
    case O_SHRINK:
    case O_GROW:
        x = pick(s, OOFS_KIND_FILE, 0);
        if (!x || (type == O_SHRINK && !x->data->len) || (type == O_GROW && x->data->len > 140000))
            return -1;
        err = oofs_open(v, x->id, &f);
        if (!err)
            err = oofs_truncate(v, &f, type == O_SHRINK ? (rnd(3) ? rnd(x->data->len) : 0)
                                                        : x->data->len + 1 + rnd(6000));
        break;
    case O_RENAME:
    case O_MOVE:
        x = pick(s, 0, 0);
        p = type == O_RENAME || !x ? 0 : pick(s, OOFS_KIND_FOLDER, 1);
        if (!x || (type == O_MOVE && (!p || p->id == x->parent || inside(s, p->id, x->id))))
            return -1;
        n = gen_name(name, x->kind == OOFS_KIND_FILE);
        oofs_begin(v);                  /* the rename, then the type its new name gives, as one */
        err = oofs_rename(v, x->parent, x->name, x->n, p ? p->id : x->parent, name, n);
        if (!err && x->kind == OOFS_KIND_FILE)
            err = oofs_type_renamed(v, x->id, x->name, x->n);
        err = oofs_end(v, err);
        break;
    case O_REPLACE:
        /* oofs-fuse's rename over an existing file: the target removed, then the rename, as one */
        x = pick(s, OOFS_KIND_FILE, 0);
        p = pick(s, OOFS_KIND_FILE, 0);
        if (!x || !p || x->id == p->id)
            return -1;
        oofs_begin(v);
        err = oofs_remove(v, p->parent, p->name, p->n);
        if (!err)
            err = oofs_rename(v, x->parent, x->name, x->n, p->parent, p->name, p->n);
        if (!err)
            err = oofs_type_renamed(v, x->id, x->name, x->n);
        err = oofs_end(v, err);
        break;
    case O_REMOVE:
        x = pick(s, OOFS_KIND_FILE, 0);
        if (!x)
            return -1;
        err = oofs_remove(v, x->parent, x->name, x->n);
        break;
    case O_RMDIR:
        x = pick(s, OOFS_KIND_FOLDER, 0);
        if (!x || x->entries)
            return -1;
        err = oofs_remove(v, x->parent, x->name, x->n);
        break;
    case O_ASET:
    case O_AREMOVE:
        x = pick(s, 0, 1);
        if (!x)
            return -1;
        memcpy(tag, rnd(2) ? "CMNT" : rnd(2) ? "ICON" : rnd(2) ? "app1" : "PREV", 4);
        if (type == O_AREMOVE) {
            err = oofs_attr_remove(v, x->id, tag);
            if (err == OOFS_ENOENT)
                return -1;
            break;
        }
        o->len = rnd(5) ? rnd(1200) : rnd(20000);
        if (x->items && x->items->len + o->len > 60000)
            return -1;
        for (k = 0; k < o->len; k++)
            data[k] = (uint8_t)rnd(256);
        err = oofs_attr_set(v, x->id, tag, data, o->len);
        break;
    case O_SET:
        x = pick(s, 0, 0);
        if (!x || oofs_get(v, x->id, &e))
            return -1;
        e.flags ^= OOFS_FL_HIDDEN;
        memcpy(e.type, rnd(2) ? "TEXT" : "mydb", 4);
        k = rnd(32);                    /* one draw at a time: an assignment's sides are in the compiler's order */
        e.finder[k] ^= (uint8_t)(1 + rnd(255));
        err = oofs_set(v, x->id, OOFS_SET_FLAGS | OOFS_SET_TYPE | OOFS_SET_FINDER, &e);
        break;
    case O_SYNC:
        err = oofs_sync(v);
        break;
    default:
        return -1;
    }
    o->err = err;
    return type;
}

static int op_choose(void)
{
    uint32_t r = rnd(100);

    if (r < 12) return O_CREATE;
    if (r < 17) return O_MKDIR;
    if (r < 22) return O_FCREATE;
    if (r < 36) return O_APPEND;
    if (r < 41) return O_OVERWRITE;
    if (r < 44) return O_GAP;
    if (r < 49) return O_SHRINK;
    if (r < 52) return O_GROW;
    if (r < 57) return O_RENAME;
    if (r < 62) return O_MOVE;
    if (r < 67) return O_REPLACE;
    if (r < 73) return O_REMOVE;
    if (r < 76) return O_RMDIR;
    if (r < 85) return O_ASET;
    if (r < 90) return O_AREMOVE;
    if (r < 96) return O_SET;
    return O_SYNC;
}

/* ---- fsck's findings, sorted ---- */

/* What a crash may leave behind: fsck -y repairs it, and nothing that was durable is lost. */
static const char *const ALLOWED[] = {
    "the volume wasn't cleanly unmounted (CLEAN is clear)",
    "free_blocks is %lu; the bitmap has %lu free",
    "block %lu is in use in the bitmap, but nothing owns it",
    "... %lu blocks in all in use that nothing owns",
    "the overflow record for ID %lu at block %lu belongs to no stream",
    0
};

struct findings {
    unsigned long allowed, bad;
    char first[200];
};

static void found(void *user, int level, const char *fmt, uint32_t a, uint32_t b)
{
    struct findings *f = user;
    int i;

    if (level != OOFS_CHK_ERROR)
        return;
    for (i = 0; ALLOWED[i]; i++)
        if (!strcmp(fmt, ALLOWED[i])) {
            f->allowed++;
            return;
        }
    if (!f->bad++)
        snprintf(f->first, sizeof f->first, fmt, (unsigned long)a, (unsigned long)b);
}

static uint8_t nodes_ref[OOFS_NODE_BUFS * OOFS_NODE_MAX], nodes_cut[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 12, 0, 0 } };

/* fsck on the cut disk: 0 when it ran, the findings in f. */
static int fsck_cut(uint8_t flags, struct findings *f, unsigned long *errors)
{
    struct oofs c;
    struct oofs_check_result r;
    int err;

    memset(f, 0, sizeof *f);
    oofs_init(&c, &cdev, oofs_hostclock, &clk, nodes_cut, OOFS_NODE_MAX);
    err = oofs_check(&c, flags, found, f, &r);
    if (errors)
        *errors = r.errors;
    return err;
}

/* ---- comparing a disk's contents with the states allowed ---- */

/* Data: x's bytes against the expected e's, where bytes at what ops[from..to] wrote over the file in place may
 * hold any of their versions since the last barrier (state low's on): the promise doesn't order bytes written in
 * place (include/oofs.h, oofs_sync). 1 if they agree. */
static int cut_low;                     /* the oldest state the cut being checked allows */

static int data_ok(const struct blob *x, const struct blob *e, uint32_t id, int from, int to)
{
    const struct sent *o;
    uint32_t i;
    int k, m;

    if (x == e)
        return 1;
    if (!x || !e || x->len != e->len)
        return 0;
    for (i = 0; i < x->len; i++) {
        if (x->b[i] == e->b[i])
            continue;
        for (k = cut_low + 1; k <= to; k++) {
            if (ops[k].id != id || !ops[k].data || i < ops[k].off || i - ops[k].off >= ops[k].len)
                continue;
            if (ops[k].data->b[i - ops[k].off] == x->b[i])
                break;
            for (m = cut_low; m < k; m++) {
                o = snap_find(&ops[m].after, id);
                if (o && o->data && i < o->data->len && o->data->b[i] == x->b[i])
                    break;
            }
            if (m < k)
                break;
        }
        if (k > to)
            return 0;
    }
    (void)from;
    return 1;
}

/* 0 if the disk's contents d are state j's (with the overwrites of ops j+1 to to allowed), else 1, or 2 when
 * only the volume's counters differ. */
static int same_state(const struct snap *d, int j, int to)
{
    const struct snap *s = &ops[j].after;
    int i;

    if (d->n != s->n)
        return 1;
    for (i = 0; i < d->n; i++) {
        const struct sent *a = &d->e[i], *b = &s->e[i];
        if (a->id != b->id || a->parent != b->parent || a->kind != b->kind || a->flags != b->flags
            || a->entries != b->entries || a->change != b->change || a->created != b->created
            || a->modified != b->modified || memcmp(a->type, b->type, 4) || memcmp(a->creator, b->creator, 4)
            || memcmp(a->finder, b->finder, 32) || a->n != b->n || memcmp(a->name, b->name, a->n)
            || a->items != b->items)
            return 1;
        if (a->kind == OOFS_KIND_FILE && !data_ok(a->data, b->data, a->id, j + 1, to))
            return 1;
    }
    if (d->next_id != s->next_id || d->change != s->change || d->files != s->files || d->folders != s->folders)
        return 2;
    return 0;
}

/* With -v: how d differs from state j, the first difference. */
static void explain(const struct snap *d, int j)
{
    const struct snap *s = &ops[j].after;
    const struct sent *a, *b;
    int i;

    for (i = 0; i < s->n; i++) {
        b = &s->e[i];
        a = snap_find(d, b->id);
        if (!a) {
            fprintf(stderr, "crash:   vs state %d: ID %lu missing\n", j, (unsigned long)b->id);
            return;
        }
        if (a->parent != b->parent || a->n != b->n || memcmp(a->name, b->name, a->n) || a->flags != b->flags
            || a->entries != b->entries || a->change != b->change || a->modified != b->modified
            || memcmp(a->type, b->type, 4) || a->items != b->items || a->data != b->data) {
            fprintf(stderr, "crash:   vs state %d: ID %lu differs: parent %lu/%lu flags %x/%x entries %lu/%lu "
                    "change %lu/%lu items %s data %s (len %lu/%lu)\n", j, (unsigned long)b->id,
                    (unsigned long)a->parent, (unsigned long)b->parent, a->flags, b->flags,
                    (unsigned long)a->entries, (unsigned long)b->entries, (unsigned long)a->change,
                    (unsigned long)b->change, a->items == b->items ? "same" : "differ",
                    a->data == b->data ? "same" : "differ", a->data ? (unsigned long)a->data->len : 0,
                    b->data ? (unsigned long)b->data->len : 0);
            if (a->data && b->data && a->data->len == b->data->len) {
                uint32_t q;
                for (q = 0; q < a->data->len && a->data->b[q] == b->data->b[q]; q++)
                    ;
                fprintf(stderr, "crash:     first byte apart %lu: %02x, not %02x\n", (unsigned long)q,
                        q < a->data->len ? a->data->b[q] : 0, q < a->data->len ? b->data->b[q] : 0);
                {
                    uint32_t lo = 0, nn = 0, run0 = 0;
                    int in = 0, okb, m2;
                    for (q = 0; q <= a->data->len; q++) {
                        okb = q == a->data->len || a->data->b[q] == b->data->b[q];
                        for (m2 = cut_low; !okb && m2 <= j + 3 && m2 <= nops; m2++) {
                            const struct sent *o2 = snap_find(&ops[m2].after, b->id);
                            if (o2 && o2->data && q < o2->data->len && o2->data->b[q] == a->data->b[q])
                                okb = 1;
                        }
                        if (!okb && !in) {
                            in = 1;
                            lo = q;
                        } else if (okb && in) {
                            in = 0;
                            if (nn++ < 6)
                                fprintf(stderr, "crash:     bytes %lu-%lu in no state\n", (unsigned long)lo,
                                        (unsigned long)q - 1);
                            run0 += q - lo;
                        }
                    }
                    fprintf(stderr, "crash:     %lu bytes in no state\n", (unsigned long)run0);
                }
            }
            return;
        }
    }
    if (d->n != s->n)
        fprintf(stderr, "crash:   vs state %d: %d entries, not %d\n", j, d->n, s->n);
}

/* Entries of d that differ from both state j and state k's, where j and k agree on them: damage past the
 * operations between. */
static int beyond(const struct snap *d, int j, int k)
{
    const struct snap *s = &ops[j].after, *t = &ops[k].after;
    struct sent *a, *b, *c;
    int i, n = 0;

    for (i = 0; i < s->n; i++) {
        b = &s->e[i];
        c = snap_find(t, b->id);
        if (!c || c->parent != b->parent || c->n != b->n || memcmp(c->name, b->name, b->n) || c->data != b->data
            || c->items != b->items || c->flags != b->flags || c->kind != b->kind)
            continue;                   /* changed between j and k */
        a = snap_find(d, b->id);
        if (!a || a->parent != b->parent || a->n != b->n || memcmp(a->name, b->name, b->n) || a->kind != b->kind
            || a->items != b->items || (a->kind == OOFS_KIND_FILE && !data_ok(a->data, b->data, b->id, j + 1, k)))
            n++;
    }
    return n;
}

/* ---- the tally ---- */

enum {
    F_FSCK,         /* fsck on the cut disk found what a crash may not leave */
    F_MOUNT,        /* the volume didn't mount */
    F_READ,         /* reading it back failed */
    F_STATE,        /* its contents aren't a state the promise allows */
    F_BEYOND,       /* ... and entries the operations in flight never touched are damaged */
    F_COUNTERS,     /* only the volume's counters differ */
    F_AFTER,        /* fsck after the mount and unmount found what a crash may not leave */
    F_REPAIR,       /* fsck -y left errors, or changed the contents */
    F_NKINDS
};
static const char *const FNAME[F_NKINDS] = {
    "fsck on the cut disk: more than a crash may leave", "doesn't mount", "can't be read back",
    "not a state the promise allows", "damage past the operation in flight", "the volume's counters only",
    "fsck after mount and unmount: more than a crash may leave", "fsck -y leaves errors or changes it"
};

static unsigned long cuts[O_NTYPES], bad[O_NTYPES], kinds[O_NTYPES][F_NKINDS], leaks[O_NTYPES], replays;
static unsigned long total_cuts, total_bad, shown, mode_cuts[4], mode_bad[4];
static const char *const MODE[4] = { "in order, none of it", "in order, a prefix", "in order, some sectors",
                                     "reordered since the barrier" };
static int verbose, sync_each, dump_writes;
static long keep_at = -1;        /* -k: the reordered cut at this write saved to crash-cut.img */
static unsigned long seed_now;

static void finding(int optype, int kind, size_t at, const char *mode, const char *why)
{
    kinds[optype][kind]++;
    if (shown < 12 || verbose) {
        shown++;
        fprintf(stderr, "crash: seed %lu, write %lu (%s), in %s: %s%s%s\n", seed_now, (unsigned long)at, mode,
                OPNAME[optype], FNAME[kind], why ? ": " : "", why ? why : "");
    }
}

/* Check the disk in cut_img, the cut at write `at` during operation k; states from..k allowed. */
static void check_cut(int k, int from, size_t at, int mi)
{
    const char *mode = MODE[mi];
    static struct snap d, d2;
    struct oofs c;
    struct findings f;
    unsigned long errors;
    int t = ops[k].type, j, r = 1, rr, err, broke = 0;

    cut_low = from;
    total_cuts++;
    cuts[t]++;
    mode_cuts[mi]++;

    /* 1. fsck, read-only, on the disk as the cut left it */
    err = fsck_cut(0, &f, 0);
    if (err || f.bad) {
        finding(t, F_FSCK, at, mode, err ? oofs_strerror(err) : f.first);
        broke = 1;
    } else if (f.allowed > 1) {
        leaks[t]++;
    }

    /* 2. it mounts */
    oofs_init(&c, &cdev, oofs_hostclock, &clk, nodes_cut, OOFS_NODE_MAX);
    err = oofs_mount(&c, OOFS_MOUNT_NOATIME);
    if (err) {
        finding(t, F_MOUNT, at, mode, oofs_strerror(err));
        total_bad++;
        bad[t]++;
        mode_bad[mi]++;
        return;
    }
    if (c.log_replayed)
        replays++;

    /* 3. its contents are a state the promise allows */
    err = snap_take(&c, &d);
    if (err) {
        finding(t, F_READ, at, mode, oofs_strerror(err));
        broke = 1;
    } else {
        for (j = k; j >= from && r; j--) {
            rr = same_state(&d, j, k);
            if (rr < r)
                r = rr;
        }
        if (r == 1) {
            int n = beyond(&d, from, k);
            finding(t, n ? F_BEYOND : F_STATE, at, mode, 0);
            if (verbose) {
                fprintf(stderr, "crash:   states %d to %d allowed\n", from, k);
                for (j = from + 1; j <= k; j++)
                    fprintf(stderr, "crash:   op %d: %s, ID %lu, at %lu, %lu bytes\n", j, OPNAME[ops[j].type],
                            (unsigned long)ops[j].id, (unsigned long)ops[j].off, (unsigned long)ops[j].len);
                for (j = k; j >= from; j--)
                    explain(&d, j);
            }
            broke = 1;
        } else if (r == 2) {
            finding(t, F_COUNTERS, at, mode, 0);
            broke = 1;
        }
    }
    oofs_unmount(&c);

    /* 4. fsck after it, then fsck -y and fsck again; the contents kept */
    err = fsck_cut(0, &f, 0);
    if (err || f.bad) {
        finding(t, F_AFTER, at, mode, err ? oofs_strerror(err) : f.first);
        broke = 1;
    }
    err = fsck_cut(OOFS_CHK_REPAIR, &f, 0);
    if (!err)
        err = fsck_cut(0, &f, &errors);
    if (err || errors) {
        finding(t, F_REPAIR, at, mode, err ? oofs_strerror(err) : f.first[0] ? f.first : "errors left");
        broke = 1;
    } else if (!d.e) {
        /* nothing to compare */
    } else {
        oofs_init(&c, &cdev, oofs_hostclock, &clk, nodes_cut, OOFS_NODE_MAX);
        err = oofs_mount(&c, OOFS_MOUNT_NOATIME | OOFS_MOUNT_RDONLY);
        if (!err)
            err = snap_take(&c, &d2);
        if (!err) {
            for (j = 0; j < d.n && d.n == d2.n; j++)
                if (d.e[j].id != d2.e[j].id || d.e[j].data != d2.e[j].data || d.e[j].items != d2.e[j].items)
                    break;
            if (d.n != d2.n || j < d.n)
                err = OOFS_ECORRUPT;
        }
        if (err) {
            finding(t, F_REPAIR, at, mode, "the contents changed");
            broke = 1;
        }
        oofs_unmount(&c);
    }
    snap_free(&d);
    snap_free(&d2);
    if (broke) {
        total_bad++;
        bad[t]++;
        mode_bad[mi]++;
    }
}

/* ---- a run ---- */

static uint8_t *base, *landed, *atbar;

static void apply(uint8_t *img, size_t i)
{
    memcpy(img + (size_t)R.w[i].lba * OOFS_SECTOR, R.pool + R.w[i].at, (size_t)R.w[i].count * OOFS_SECTOR);
}

static void apply_sector(uint8_t *img, size_t i, uint32_t s)
{
    memcpy(img + (size_t)(R.w[i].lba + s) * OOFS_SECTOR, R.pool + R.w[i].at + (size_t)s * OOFS_SECTOR,
           OOFS_SECTOR);
}

/* The operation whose writes hold write i. */
static int op_of(size_t i)
{
    int lo = 1, hi = nops;

    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (ops[mid].we <= i)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* The operations done before write i's last barrier (those the barrier made durable). */
static int durable_before(size_t i)
{
    size_t b = 0, k;
    int j;

    for (k = 0; k < R.nbar && R.bar[k] <= i; k++)
        b = R.bar[k];
    for (j = 0; j < nops && ops[j + 1].we <= b; j++)
        ;
    return j;
}

static size_t barrier_before(size_t i)
{
    size_t b = 0, k;

    for (k = 0; k < R.nbar && R.bar[k] <= i; k++)
        b = R.bar[k];
    return b;
}

static int run(unsigned long seed, unsigned long nop, unsigned long ncuts)
{
    static struct oofs v;
    struct oofs_mkfs_opts o;
    size_t i, b, lastb = 0;
    unsigned long tried = 0;
    int k, t, err;
    uint8_t *chosen = 0;

    seed_now = seed;
    rng = seed * 0x9E3779B97F4A7C15ULL + 7;
    memset(R.img, 0, (size_t)SECTORS * OOFS_SECTOR);
    R.nw = R.npool = R.nbar = 0;
    R.recording = 0;
    oofs_init(&v, &R.dev, oofs_hostclock, &clk, nodes_ref, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.block_shift = (uint8_t)(seed % 3 == 2 ? 10 : 9);
    o.node_shift = (uint8_t)(seed % 4 == 3 ? 12 : 11);
    o.total_blocks = SECTORS >> (o.block_shift - 9);
    o.log_nodes = oofs_mkfs_default_log(o.total_blocks, o.block_shift, o.node_shift);
    o.name = (const uint8_t *)"Crash";
    o.name_length = 5;
    if (oofs_mkfs(&v, &o) || oofs_mount(&v, OOFS_MOUNT_NOATIME)) {
        fprintf(stderr, "crash: mkfs and mount failed\n");
        return 2;
    }
    memcpy(base, R.img, (size_t)SECTORS * OOFS_SECTOR);
    if (dump_writes)
        printf("crash: seed %lu: log at sector %lu, %u sectors used, descriptors of %u\n", seed,
               (unsigned long)v.log_lba, v.log_lim, v.log_desc);
    memset(&ops[0], 0, sizeof ops[0]);
    if (snap_take(&v, &ops[0].after)) {
        fprintf(stderr, "crash: the new volume can't be read\n");
        return 2;
    }
    R.recording = 1;
    nops = 0;
    for (k = 1; k <= (int)nop && k <= MAXOPS; k++) {
        struct op *o2 = &ops[k];
        unsigned long c0 = R.calls, s0 = R.sectors_written, b0 = R.barriers;
        memset(o2, 0, sizeof *o2);
        o2->ws = R.nw;
        do {
            t = op_choose();
        } while (op_run(&v, &ops[k - 1].after, t, o2) < 0 && ++tried < 100000);
        if (sync_each && t != O_SYNC && !o2->err)
            o2->err = oofs_sync(&v);
        o2->type = t;
        o2->we = R.nw;
        o2->calls = R.calls - c0;
        o2->sectors = R.sectors_written - s0;
        o2->barriers = R.barriers - b0;
        if (o2->err && o2->err != OOFS_ENOSPC && o2->err != OOFS_EEXIST) {
            fprintf(stderr, "crash: seed %lu op %d (%s): %s\n", seed, k, OPNAME[t], oofs_strerror(o2->err));
            return 2;
        }
        err = snap_take(&v, &o2->after);
        if (err) {
            fprintf(stderr, "crash: seed %lu op %d (%s): reading back: %s\n", seed, k, OPNAME[t],
                    oofs_strerror(err));
            return 2;
        }
        nops = k;
    }
    R.recording = 0;
    {
        struct oofs_check_result res;
        struct findings f;
        oofs_unmount(&v);
        memset(&f, 0, sizeof f);
        if (oofs_check(&v, 0, found, &f, &res) || res.errors) {
            fprintf(stderr, "crash: seed %lu: fsck finds the uncut volume wrong: %s\n", seed, f.first);
            return 2;
        }
    }

    if (dump_writes) {
        size_t bi = 0;
        for (i = 0; i < R.nw; i++) {
            while (bi < R.nbar && R.bar[bi] == i) {
                printf("crash: seed %lu: barrier\n", seed);
                bi++;
            }
            const uint8_t *q = R.pool + R.w[i].at;
            printf("crash: seed %lu: write %lu, op %d (%s): sector %lu, %lu sectors: %02x%02x%02x%02x %02x%02x%02x%02x "
                   "%02x%02x%02x%02x %02x%02x%02x%02x\n", seed, (unsigned long)i, op_of(i),
                   OPNAME[ops[op_of(i)].type], (unsigned long)R.w[i].lba, (unsigned long)R.w[i].count, q[0], q[1],
                   q[2], q[3], q[16], q[17], q[18], q[19], q[20], q[21], q[22], q[23], q[24], q[25], q[26], q[27]);
        }
    }

    /* the cut points: every write, or ncuts of them at random */
    if (ncuts && ncuts < R.nw) {
        chosen = calloc(R.nw, 1);
        if (!chosen)
            exit(2);
        for (i = 0; i < ncuts; i++)
            chosen[rnd((uint32_t)R.nw)] = 1;
    }
    memcpy(landed, base, (size_t)SECTORS * OOFS_SECTOR);
    memcpy(atbar, base, (size_t)SECTORS * OOFS_SECTOR);
    for (i = 0; i < R.nw; i++) {
        b = barrier_before(i);
        while (lastb < b)
            apply(atbar, lastb++);
        if (!chosen || chosen[i]) {
            int kk = op_of(i);
            uint32_t cnt = R.w[i].count, s, p;

            /* in order: none of write i */
            memcpy(cut_img, landed, (size_t)SECTORS * OOFS_SECTOR);
            check_cut(kk, kk - 1, i, 0);
            if (cnt > 1) {
                /* a prefix of its sectors */
                p = 1 + rnd(cnt - 1);
                memcpy(cut_img, landed, (size_t)SECTORS * OOFS_SECTOR);
                for (s = 0; s < p; s++)
                    apply_sector(cut_img, i, s);
                check_cut(kk, kk - 1, i, 1);
                /* any of its sectors */
                memcpy(cut_img, landed, (size_t)SECTORS * OOFS_SECTOR);
                for (s = 0; s < cnt; s++)
                    if (rnd(2))
                        apply_sector(cut_img, i, s);
                check_cut(kk, kk - 1, i, 2);
            }
            /* reordered: since the last barrier, any of the sectors */
            if (b < i) {
                size_t w;
                memcpy(cut_img, atbar, (size_t)SECTORS * OOFS_SECTOR);
                for (w = b; w <= i; w++)
                    for (s = 0; s < R.w[w].count; s++)
                        if (rnd(2))
                            apply_sector(cut_img, w, s);
                if ((long)i == keep_at) {
                    FILE *fp = fopen("crash-cut.img", "wb");
                    if (fp) {
                        fwrite(cut_img, OOFS_SECTOR, SECTORS, fp);
                        fclose(fp);
                    }
                    fp = fopen("crash-landed.img", "wb");
                    if (fp) {
                        fwrite(landed, OOFS_SECTOR, SECTORS, fp);
                        fclose(fp);
                    }
                }
                check_cut(kk, durable_before(i), i, 3);
            }
        }
        apply(landed, i);
    }
    free(chosen);
    for (k = 0; k <= nops; k++)
        snap_free(&ops[k].after);
    blobs_free();
    return 0;
}

int main(int argc, char **argv)
{
    unsigned long seed = 1, runs = 4, nop = 40, ncuts = 0, r, opcalls[O_NTYPES], opsecs[O_NTYPES],
                  opbars[O_NTYPES], opn[O_NTYPES];
    int i, t, rc = 0;
    clock_t t0 = clock();

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v"))
            verbose = 1;
        else if (!strcmp(argv[i], "-S"))
            sync_each = 1;
        else if (!strcmp(argv[i], "-w"))
            dump_writes = 1;
        else if (i + 1 < argc && !strcmp(argv[i], "-k"))
            keep_at = strtol(argv[++i], 0, 0);
        else if (i + 1 < argc && !strcmp(argv[i], "-s"))
            seed = strtoul(argv[++i], 0, 0);
        else if (i + 1 < argc && !strcmp(argv[i], "-r"))
            runs = strtoul(argv[++i], 0, 0);
        else if (i + 1 < argc && !strcmp(argv[i], "-n"))
            nop = strtoul(argv[++i], 0, 0);
        else if (i + 1 < argc && !strcmp(argv[i], "-c"))
            ncuts = strtoul(argv[++i], 0, 0);
        else {
            fprintf(stderr, "usage: crash [-s seed] [-r runs] [-n ops] [-c cuts] [-S] [-w] [-k write] [-v]\n");
            return 2;
        }
    }
    R.dev.user = 0;
    R.dev.read = r_read;
    R.dev.write = r_write;
    R.dev.barrier = r_barrier;
    R.dev.sectors = SECTORS;
    R.img = malloc((size_t)SECTORS * OOFS_SECTOR);
    cut_img = malloc((size_t)SECTORS * OOFS_SECTOR);
    base = malloc((size_t)SECTORS * OOFS_SECTOR);
    landed = malloc((size_t)SECTORS * OOFS_SECTOR);
    atbar = malloc((size_t)SECTORS * OOFS_SECTOR);
    if (!R.img || !cut_img || !base || !landed || !atbar)
        return 2;
    memset(opcalls, 0, sizeof opcalls);
    memset(opsecs, 0, sizeof opsecs);
    memset(opbars, 0, sizeof opbars);
    memset(opn, 0, sizeof opn);
    for (r = 0; r < runs; r++) {
        int k;
        rc = run(seed + r, nop, ncuts);
        if (rc)
            return rc;
        for (k = 1; k <= nops; k++) {
            t = ops[k].type;
            opn[t]++;
            opcalls[t] += ops[k].calls;
            opsecs[t] += ops[k].sectors;
            opbars[t] += ops[k].barriers;
        }
    }
    printf("crash: %lu runs of %lu operations from seed %lu: %lu cuts, %lu broke a rule (%.1f s)\n", runs, nop, seed,
           total_cuts, total_bad, (double)(clock() - t0) / CLOCKS_PER_SEC);
    printf("crash: %-28s %6s %6s %6s %6s %8s %8s %6s  %s\n", "operation", "ops", "cuts", "broke", "leaks",
           "writes", "sectors", "bars", "(each op, on average)");
    for (t = 0; t < O_NTYPES; t++) {
        if (!opn[t])
            continue;
        printf("crash: %-28s %6lu %6lu %6lu %6lu %8.1f %8.1f %6.2f\n", OPNAME[t], opn[t], cuts[t], bad[t], leaks[t],
               (double)opcalls[t] / opn[t], (double)opsecs[t] / opn[t], (double)opbars[t] / opn[t]);
        for (i = 0; i < F_NKINDS; i++)
            if (kinds[t][i])
                printf("crash:     %6lu  %s\n", kinds[t][i], FNAME[i]);
    }
    for (i = 0; i < 4; i++)
        printf("crash: %-30s %6lu cuts, %6lu broke a rule\n", MODE[i], mode_cuts[i], mode_bad[i]);
    printf("crash: %lu cuts had transactions to replay at mount\n", replays);
    return total_bad ? 1 : 0;
}
