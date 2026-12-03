/* model.c: the model test. Random sequences of create, remove, rename and move, lookup (by name, ID and path),
 * readdir, a file's write, read and truncate, and (F5) the attribute stream's items set, removed and read and a
 * record's type set, run against liboofs and against a small model in memory of what
 * the volume should hold; each call's result is compared with the model's, the entries it touched after each step
 * (a file's length and every byte the call touched), and everything (every entry, every folder's listing, every
 * file's bytes, the counts and counters) every so often and at the end of each run, when fsck must find the
 * volume clean. Seeded and repeatable. Block sizes go round 512 bytes, 1 KiB and 4 KiB from run to run; writes
 * of many sizes at many offsets, to many files in turn, fragment the files into the overflow tree.
 *
 *   model [-s seed] [-r runs] [-n ops] [-N node_shift]     (defaults: seed 1, 3 runs, 3000 ops, nodes 11-13)
 *
 * The model is independent of the library's code: its own name rules, and the fold and order tables (the spec's
 * data) for case-insensitive names and the listing's order. Its names come from a small alphabet, so that names
 * collide in any case, and a few are long, so that 2 KiB nodes make deep trees. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oofs.h"
#include "oofs_host.h"
#include "oofs_order.h"

#define MAXE        3000        /* entries the model holds at most */
#define SECTORS     (128u * 2048u)  /* a 128 MiB volume */

struct ment {
    uint32_t id, parent, entries, change;
    uint16_t kind;
    uint8_t  live, n;
    uint8_t  name[255];
    uint8_t *data;              /* a file's bytes: len of them, room for cap */
    uint32_t len, cap;
    uint8_t  type[4];           /* none: four 0 bytes */
    uint8_t  nit;               /* attribute items, in order of their tags */
    struct mitem { uint8_t tag[4]; uint32_t len; uint8_t *v; } it[6];
};

/* The tags the model's items take: few, so that they're often replaced and removed. */
static const char *const TAGS[6] = { "A b~", "CMNT", "ICON", "PREV", "app1", "zz z" };
#define ATTR_BUDGET (16UL << 20)    /* the items' bytes the model keeps at most */
static unsigned long attr_total, st_aset, st_arem, st_aget, st_type;

#define DATA_MAX    (24UL << 20)    /* the files' bytes the model keeps at most: the volume never fills */

static struct ment m[MAXE + 1];     /* m[0] the root */
static int nm;
static uint32_t m_next_id, m_change, m_files, m_folders;

static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 9, 0, 0 } };
static struct oofs_ramdev ram;
static struct oofs v;
static uint64_t rng;
static unsigned long step, fails, seed_now;
static unsigned long st_ok[4], st_err[4], st_depth, st_live;     /* create, remove, rename, lookup */
static unsigned long st_write, st_read, st_trunc, st_bytes, st_over;
static unsigned long data_total;
static int ns_now, bs_now;
static uint8_t io[600000], io2[600000 + 1200];  /* io2: a write read back with 600 bytes either side */

static uint32_t rnd(uint32_t n)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return n ? (uint32_t)((rng * 2685821657736338717ULL) >> 33) % n : 0;
}

static void fail(const char *what, long a, long b)
{
    fails++;
    if (fails <= 20)
        fprintf(stderr, "model: seed %lu nodes %d blocks %d step %lu: %s (%ld, %ld)\n", seed_now, 1 << ns_now,
                1 << bs_now, step, what, a, b);
}

/* ---- the model's own rules ---- */

static int name_ok(const uint8_t *s, int n)
{
    int i, utf8 = 0;

    if (n < 1 || n > 255)
        return 0;
    for (i = 0; i < n; i++) {
        if (s[i] < 0x20 || (s[i] >= 0x7F && s[i] <= 0xA0) || s[i] == '/' || s[i] == ':' || s[i] == 0xAD)
            return 0;
        utf8 += s[i] >= 0x80 ? 2 : 1;
    }
    if (utf8 > 255)
        return 0;
    return !(s[0] == '.' && (n == 1 || (n == 2 && s[1] == '.')));
}

/* Names compared as keys: folded, then by their places; a prefix first. */
static int name_cmp(const uint8_t *a, int na, const uint8_t *b, int nb)
{
    int i;

    for (i = 0; i < na && i < nb; i++) {
        int x = oofs_order[oofs_fold[a[i]]], y = oofs_order[oofs_fold[b[i]]];
        if (x != y)
            return x - y;
    }
    return na - nb;
}

static int find_id(uint32_t id)
{
    int i;

    for (i = 0; i < nm; i++)
        if (m[i].live && m[i].id == id)
            return i;
    return -1;
}

static int find_name(uint32_t parent, const uint8_t *s, int n)
{
    int i;

    for (i = 1; i < nm; i++)
        if (m[i].live && m[i].parent == parent && name_cmp(m[i].name, m[i].n, s, n) == 0)
            return i;
    return -1;
}

/* Is a below (or is) folder f? */
static int under(int a, uint32_t f)
{
    while (a >= 0) {
        if (m[a].id == f)
            return 1;
        if (m[a].id == OOFS_ID_ROOT)
            return 0;
        a = find_id(m[a].parent);
    }
    return 0;
}

/* ---- names ---- */

static int gen_name(uint8_t *s)
{
    static const char alpha[] = "aAbBeE\xE9\xC9xX\xDF\xFFz0 .-";
    int n, i, r = (int)rnd(100);

    if (r < 3) {                                /* a name the rules refuse */
        static const char *const bad[] = { ".", "..", "a/b", "c:d", "", "\x01" "x", "x\xA0" "y", "q\xAD" };
        const char *b = bad[rnd(8)];
        n = (int)strlen(b);
        if (b[0] == 'q')
            n = 2;
        memcpy(s, b, (size_t)n);
        return n;
    }
    n = r < 15 ? 100 + (int)rnd(156) : 1 + (int)rnd(r < 50 ? 2 : 6);
    for (i = 0; i < n; i++)
        s[i] = (uint8_t)alpha[rnd(sizeof alpha - 1)];
    if (n > 100)
        for (i = 0; i < 6; i++)                 /* long ones mostly differ; some are too long as UTF-8 */
            s[i] = (uint8_t)('a' + rnd(26));
    return n;
}

/* The name in another case, letter by letter at random. */
static void recase(uint8_t *d, const uint8_t *s, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        uint8_t f = oofs_fold[s[i]];
        d[i] = rnd(2) ? f : oofs_upper[f];
    }
}

static int rand_folder(void)
{
    int i, tries;

    for (tries = 0; tries < 20; tries++) {
        i = (int)rnd((uint32_t)nm);
        if (m[i].live && m[i].kind == OOFS_KIND_FOLDER)
            return i;
    }
    return 0;
}

static int rand_live(void)
{
    int i, tries;

    for (tries = 0; tries < 20; tries++) {
        i = 1 + (int)rnd((uint32_t)(nm > 1 ? nm - 1 : 1));
        if (i < nm && m[i].live)
            return i;
    }
    return -1;
}

/* ---- comparing ---- */

static void same(int i, const struct oofs_entry *e, const char *what)
{
    if (e->id != m[i].id || e->kind != m[i].kind || e->name_length != m[i].n
        || memcmp(e->name, m[i].name, m[i].n) != 0 || (i && e->parent != m[i].parent))
        fail(what, (long)m[i].id, (long)e->id);
    if (m[i].kind == OOFS_KIND_FOLDER && (e->entries != m[i].entries || e->change != m[i].change))
        fail("a folder's entries or change counter", (long)e->entries, (long)m[i].entries);
    if (m[i].kind == OOFS_KIND_FILE && e->data_length != m[i].len)
        fail("a file's length", (long)e->data_length, (long)m[i].len);
    if (memcmp(e->type, m[i].type, 4))
        fail("a record's type", (long)m[i].id, 0);
}

/* Entry i's items, listed and read back, against the model's. */
static void check_attrs(int i)
{
    uint8_t t[4], prev[4];
    uint32_t len, got;
    int k = 0, err;

    err = oofs_attr_next(&v, m[i].id, 0, t, &len);
    while (!err) {
        if (k >= m[i].nit || memcmp(t, m[i].it[k].tag, 4) || len != m[i].it[k].len) {
            fail("an item listed that the model hasn't", (long)m[i].id, k);
            return;
        }
        err = oofs_attr_get(&v, m[i].id, t, io, sizeof io, &got);
        if (err || got != len || memcmp(io, m[i].it[k].v, len)) {
            uint32_t at;
            for (at = 0; at < len && io[at] == m[i].it[k].v[at]; at++)
                ;
            fail("an item's value (ID, the first byte wrong)", (long)m[i].id, err ? err : (long)at);
            return;
        }
        k++;
        memcpy(prev, t, 4);
        err = oofs_attr_next(&v, m[i].id, prev, t, &len);
    }
    if (err != OOFS_ENOENT || k != m[i].nit)
        fail("the items listed", (long)m[i].id, err ? err : k);
}

static void items_free(int i)
{
    int k;

    for (k = 0; k < m[i].nit; k++) {
        attr_total -= m[i].it[k].len;
        free(m[i].it[k].v);
    }
    m[i].nit = 0;
}

/* A file's bytes, read back in pieces of random sizes, against the model's. */
static void check_data(int i)
{
    struct oofs_file f;
    uint32_t pos = 0, got, want;
    int err = oofs_open(&v, m[i].id, &f);

    if (err) {
        fail("open", (long)m[i].id, err);
        return;
    }
    if (f.length != m[i].len)
        fail("open's length", (long)f.length, (long)m[i].len);
    while (pos <= m[i].len) {
        want = 1 + rnd(rnd(4) ? 70000 : sizeof io - 1);
        err = oofs_read(&v, &f, pos, io, want, &got);
        if (err || got != (m[i].len - pos < want ? m[i].len - pos : want)) {
            fail("read's count", err ? err : (long)got, (long)pos);
            return;
        }
        if (got && memcmp(io, m[i].data + pos, got)) {
            fail("read's bytes", (long)m[i].id, (long)pos);
            return;
        }
        if (!got)
            break;
        pos += got;
    }
}

static void check_one(int i)
{
    struct oofs_entry e;
    int err = oofs_get(&v, m[i].id, &e);

    if (err)
        fail("get by ID", (long)m[i].id, err);
    else
        same(i, &e, "get by ID");
}

static void check_listing(int f)
{
    static struct oofs_entry e;
    static int kids[MAXE];
    int nk = 0, i, j, t, err, got = 0;

    for (i = 1; i < nm; i++)
        if (m[i].live && m[i].parent == m[f].id)
            kids[nk++] = i;
    for (i = 1; i < nk; i++)
        for (j = i; j > 0 && name_cmp(m[kids[j - 1]].name, m[kids[j - 1]].n, m[kids[j]].name, m[kids[j]].n) > 0;
             j--) {
            t = kids[j];
            kids[j] = kids[j - 1];
            kids[j - 1] = t;
        }
    err = oofs_readdir(&v, m[f].id, 0, &e);
    while (!err) {
        if (got >= nk) {
            fail("readdir gives more than the model holds", (long)m[f].id, got);
            break;
        }
        same(kids[got], &e, "readdir's entry, in order");
        got++;
        err = oofs_readdir(&v, m[f].id, &e, &e);
    }
    if (err != OOFS_ENOENT)
        fail("readdir failed", (long)m[f].id, err);
    if (got != nk)
        fail("readdir's count", got, nk);
}

static void check_all(void)
{
    int i;

    for (i = 0; i < nm; i++)
        if (m[i].live) {
            check_one(i);
            check_attrs(i);
            if (m[i].kind == OOFS_KIND_FOLDER)
                check_listing(i);
            else
                check_data(i);
        }
    if (v.hdr.next_id != m_next_id || v.hdr.change != m_change || v.hdr.file_count != m_files
        || v.hdr.folder_count != m_folders)
        fail("the volume's counts", (long)v.hdr.next_id, (long)m_next_id);
}

/* fsck's findings, shown when it finds the volume wrong */
static void report(void *user, int level, const char *fmt, uint32_t a, uint32_t b)
{
    (void)user;
    if (level == OOFS_CHK_INFO || fails > 20)
        return;
    fprintf(stderr, "model: fsck: ");
    fprintf(stderr, fmt, (unsigned long)a, (unsigned long)b);
    fputc('\n', stderr);
}

static void fsck_clean(void)
{
    struct oofs_check_result res;
    int err = oofs_unmount(&v);

    if (!err)
        err = oofs_check(&v, 0, report, 0, &res);
    if (err || res.errors)
        fail("fsck finds errors", err, err ? 0 : (long)res.errors);
    if (oofs_mount(&v, 0))
        fail("mount after fsck", 0, 0);
}

/* ---- the operations ---- */

static void touch(uint32_t folder)
{
    int f = find_id(folder);
    m[f].change++;
}

static void op_create(void)
{
    struct oofs_entry e;
    uint8_t s[256];
    int n = gen_name(s), f = rand_folder(), want, err, i;
    uint16_t kind = rnd(3) ? OOFS_KIND_FILE : OOFS_KIND_FOLDER;
    uint32_t parent = m[f].id;

    if (rnd(30) == 0) {
        i = rand_live();
        if (i > 0)
            parent = m[i].id;                   /* maybe a file */
    } else if (rnd(60) == 0) {
        parent = 9999999;
    }
    f = find_id(parent);
    if (!name_ok(s, n))
        want = OOFS_ENAME;
    else if (f < 0)
        want = OOFS_ENOENT;
    else if (m[f].kind != OOFS_KIND_FOLDER)
        want = OOFS_ENOTDIR;
    else if (find_name(parent, s, n) >= 0)
        want = OOFS_EEXIST;
    else
        want = 0;
    /* a slot for it: a new one, or one a removed entry left */
    for (i = nm < MAXE ? nm : 1; i < nm && m[i].live; i++)
        ;
    if (i == MAXE)
        return;
    err = oofs_create(&v, parent, s, (uint16_t)n, kind, &e);
    if (err) st_err[0]++; else st_ok[0]++;
    if (err != want) {
        fail("create's result", err, want);
        return;
    }
    if (err)
        return;
    if (i == nm)
        nm++;
    memset(&m[i], 0, sizeof m[i]);
    m[i].id = m_next_id++;
    m[i].parent = parent;
    m[i].kind = kind;
    m[i].live = 1;
    m[i].n = (uint8_t)n;
    m[i].change = 1;
    memcpy(m[i].name, s, (size_t)n);
    m[f].entries++;
    m[f].change++;
    m_change++;
    if (kind == OOFS_KIND_FILE)
        m_files++;
    else
        m_folders++;
    same(i, &e, "create's entry");
    check_one(i);
    check_one(f);
}

static void op_remove(void)
{
    uint8_t s[256];
    int i = rand_live(), n, want, err, f;
    uint32_t parent;

    if (i < 0 || rnd(10) == 0) {
        n = gen_name(s);
        f = rand_folder();
        parent = m[f].id;
        i = name_ok(s, n) ? find_name(parent, s, n) : -1;
    } else {
        parent = m[i].parent;
        n = m[i].n;
        recase(s, m[i].name, n);
    }
    if (!name_ok(s, n))
        want = OOFS_ENAME;
    else if (i < 0)
        want = OOFS_ENOENT;
    else if (m[i].kind == OOFS_KIND_FOLDER && m[i].entries)
        want = OOFS_ENOTEMPTY;
    else
        want = 0;
    err = oofs_remove(&v, parent, s, (uint16_t)n);
    if (err) st_err[1]++; else st_ok[1]++;
    if (err != want) {
        fail("remove's result", err, want);
        return;
    }
    if (err)
        return;
    m[i].live = 0;
    items_free(i);
    data_total -= m[i].len;
    free(m[i].data);
    m[i].data = 0;
    m[i].len = m[i].cap = 0;
    f = find_id(parent);
    m[f].entries--;
    m[f].change++;
    m_change++;
    if (m[i].kind == OOFS_KIND_FILE)
        m_files--;
    else
        m_folders--;
    if (oofs_get(&v, m[i].id, 0) != OOFS_ENOENT)
        fail("a removed entry is still found by ID", (long)m[i].id, 0);
    check_one(f);
}

static void op_rename(void)
{
    uint8_t s[256], d[256];
    int i = rand_live(), n, dn, want, err, f, g, j;
    uint32_t parent, np;

    if (i < 0)
        return;
    parent = m[i].parent;
    n = m[i].n;
    recase(s, m[i].name, n);
    g = rand_folder();
    if (rnd(25) == 0 && (j = rand_live()) > 0)
        g = j;                                  /* maybe a file */
    np = m[g].id;
    switch (rnd(4)) {
    case 0:                                     /* the same name, in another case, maybe elsewhere */
        dn = n;
        recase(d, m[i].name, n);
        if (rnd(2))
            np = parent;
        break;
    case 1:                                     /* a sibling's name there */
        j = rand_live();
        if (j > 0) {
            np = m[j].parent;
            dn = m[j].n;
            recase(d, m[j].name, dn);
            break;
        }
        /* fall through */
    default:
        dn = gen_name(d);
        break;
    }
    f = find_id(np);
    if (!name_ok(s, n) || !name_ok(d, dn))
        want = OOFS_ENAME;
    else if (f < 0)
        want = OOFS_ENOENT;
    else if (m[f].kind != OOFS_KIND_FOLDER)
        want = OOFS_ENOTDIR;
    else if (m[i].kind == OOFS_KIND_FOLDER && under(f, m[i].id))
        want = OOFS_EINVAL;
    else if (np == parent && name_cmp(m[i].name, n, d, dn) == 0)
        want = 0;
    else if (find_name(np, d, dn) >= 0)
        want = OOFS_EEXIST;
    else
        want = 0;
    err = oofs_rename(&v, parent, s, (uint16_t)n, np, d, (uint16_t)dn);
    if (err) st_err[2]++; else st_ok[2]++;
    if (err != want) {
        fail("rename's result", err, want);
        return;
    }
    if (err)
        return;
    if (np == parent && name_cmp(m[i].name, n, d, dn) == 0) {
        if (memcmp(m[i].name, d, (size_t)n) != 0) {
            memcpy(m[i].name, d, (size_t)n);
            touch(parent);
            m_change++;
        }
    } else {
        if (np == parent) {
            touch(parent);
        } else {
            m[find_id(parent)].entries--;
            touch(parent);
            m[f].entries++;
            m[f].change++;
        }
        m[i].parent = np;
        m[i].n = (uint8_t)dn;
        memcpy(m[i].name, d, (size_t)dn);
        m_change++;
    }
    check_one(i);
    check_one(find_id(parent));
    check_one(f);
}

static void op_lookup(void)
{
    static uint8_t path[16384];
    struct oofs_entry e;
    uint8_t s[256];
    static uint32_t chain[MAXE];
    int i = rand_live(), n, err, len = 0, k, depth;

    if (i < 0)
        return;
    n = m[i].n;
    recase(s, m[i].name, n);
    err = oofs_lookup(&v, m[i].parent, s, (uint16_t)n, &e);
    if (err)
        fail("lookup by name", (long)m[i].id, err);
    else
        same(i, &e, "lookup by name");
    /* by path, from the root, in any case */
    depth = 0;
    for (k = i; k > 0 && depth < MAXE; k = find_id(m[k].parent))
        chain[depth++] = (uint32_t)k;
    while (depth-- > 0) {
        k = (int)chain[depth];
        if (len + m[k].n + 2 > (int)sizeof path)
            return;
        path[len++] = '/';
        if (rnd(8) == 0)
            path[len++] = '/';
        recase(path + len, m[k].name, m[k].n);
        len += m[k].n;
    }
    err = oofs_resolve(&v, path, (uint16_t)len, &e);
    if (err)
        fail("resolve", (long)m[i].id, err);
    else
        same(i, &e, "resolve");
}

/* ---- a file's bytes ---- */

static int rand_file(void)
{
    int i, tries;

    for (tries = 0; tries < 40; tries++) {
        i = 1 + (int)rnd((uint32_t)(nm > 1 ? nm - 1 : 1));
        if (i < nm && m[i].live && m[i].kind == OOFS_KIND_FILE)
            return i;
    }
    return -1;
}

static void room(int i, uint32_t n)
{
    uint32_t c = m[i].cap ? m[i].cap : 4096;

    if (n <= m[i].cap)
        return;
    while (c < n)
        c *= 2;
    m[i].data = realloc(m[i].data, c);
    if (!m[i].data)
        abort();
    memset(m[i].data + m[i].cap, 0, c - m[i].cap);
    m[i].cap = c;
}

/* A size: mostly small, some a few blocks, a few large. */
static uint32_t rand_size(void)
{
    uint32_t r = rnd(100);

    if (r < 55)
        return rnd(2000);
    if (r < 90)
        return rnd(20000);
    return rnd(sizeof io);
}

static void op_write(void)
{
    struct oofs_file f;
    uint32_t off, n, done, k, want;
    int i = rand_file(), err, where = (int)rnd(10);

    if (i < 0)
        return;
    n = rand_size();
    if (where < 5)
        off = m[i].len;                         /* an append */
    else if (where < 8)
        off = m[i].len ? rnd(m[i].len) : 0;     /* over what is there, maybe past */
    else
        off = m[i].len + rnd(rnd(2) ? 3000 : 100000);   /* past the end: a gap of zeros */
    if (data_total + (off + n > m[i].len ? off + n - m[i].len : 0) > DATA_MAX)
        return;
    for (k = 0; k < n; k++)
        io[k] = (uint8_t)(rng >> (k & 31)) ^ (uint8_t)k;
    err = oofs_open(&v, m[i].id, &f);
    if (!err)
        err = oofs_write(&v, &f, off, io, n, &done);
    st_write++;
    if (err || done != n) {
        fail("write", err ? err : (long)done, (long)n);
        return;
    }
    if (n && off + n > m[i].len) {
        room(i, off + n);
        memset(m[i].data + m[i].len, 0, off - (off > m[i].len ? m[i].len : off));
        data_total += off + n - m[i].len;
        m[i].len = off + n;
    }
    if (n)
        memcpy(m[i].data + off, io, n);
    st_bytes += n;
    if (n) {
        m[find_id(m[i].parent)].change++;
        m_change++;
    }
    if (f.length != m[i].len)
        fail("write's length", (long)f.length, (long)m[i].len);
    /* the bytes just written, and either side of them */
    k = off > 600 ? off - 600 : 0;
    err = oofs_read(&v, &f, k, io2, n + 1200, &done);
    want = k < m[i].len ? (m[i].len - k < n + 1200 ? m[i].len - k : n + 1200) : 0;
    if (err || done != want || (done && memcmp(io2, m[i].data + k, done)))
        fail("read after write", err ? err : (long)done, (long)off);
    check_one(i);
}

static void op_read(void)
{
    struct oofs_file f;
    uint32_t off, n, got, want;
    int i = rand_file(), err;

    if (i < 0)
        return;
    off = rnd(m[i].len + 2000);
    n = rand_size();
    err = oofs_open(&v, m[i].id, &f);
    if (!err)
        err = oofs_read(&v, &f, off, io, n, &got);
    st_read++;
    want = off < m[i].len ? (m[i].len - off < n ? m[i].len - off : n) : 0;
    if (err || got != want || (got && memcmp(io, m[i].data + off, got)))
        fail("read", err ? err : (long)got, (long)want);
}

static void op_truncate(void)
{
    struct oofs_file f;
    uint32_t to;
    int i = rand_file(), err;

    if (i < 0)
        return;
    switch (rnd(4)) {
    case 0: to = 0; break;
    case 1: to = m[i].len + rand_size(); break;
    default: to = m[i].len ? rnd(m[i].len) : rand_size(); break;
    }
    if (to > m[i].len && data_total + (to - m[i].len) > DATA_MAX)
        return;
    err = oofs_open(&v, m[i].id, &f);
    if (!err)
        err = oofs_truncate(&v, &f, to);
    st_trunc++;
    if (err) {
        fail("truncate", err, (long)to);
        return;
    }
    if (to != m[i].len) {
        if (to > m[i].len) {
            room(i, to);
            memset(m[i].data + m[i].len, 0, to - m[i].len);
            data_total += to - m[i].len;
        } else {
            data_total -= m[i].len - to;
        }
        m[i].len = to;
        m[find_id(m[i].parent)].change++;
        m_change++;
    }
    if (f.length != to)
        fail("truncate's length", (long)f.length, (long)to);
    check_one(i);
}

/* ---- the attribute stream's items, and the type ---- */

/* The parent's counter and the volume's: a listing's field of entry i changed. */
static void listed(int i)
{
    int f = i ? find_id(m[i].parent) : -1;

    if (f >= 0)
        m[f].change++;
    m_change++;
}

static void op_attr(void)
{
    const uint8_t *tag = (const uint8_t *)TAGS[rnd(6)];
    uint32_t len, got, k;
    int i = rnd(10) ? rand_live() : 0, r = (int)rnd(10), at, err, want;

    if (i < 0)
        i = 0;
    for (at = 0; at < m[i].nit && memcmp(m[i].it[at].tag, tag, 4) < 0; at++)
        ;
    int have = at < m[i].nit && !memcmp(m[i].it[at].tag, tag, 4);
    if (r < 6) {
        len = rnd(40) == 0 ? OOFS_ATTR_MAX + rnd(2) : rnd(5) == 0 ? rnd(70000) : rnd(3000);
        if (len <= OOFS_ATTR_MAX && attr_total + len > ATTR_BUDGET)
            return;
        for (k = 0; k < len; k++)
            io[k] = (uint8_t)(rng >> (k & 31)) ^ (uint8_t)(k * 3);
        want = len > OOFS_ATTR_MAX ? OOFS_EFBIG : 0;
        err = oofs_attr_set(&v, m[i].id, tag, io, len);
        st_aset++;
        if (err != want) {
            fail("an item's set", err, want);
            return;
        }
        if (err)
            return;
        if (have) {
            attr_total -= m[i].it[at].len;
            free(m[i].it[at].v);
        } else {
            memmove(&m[i].it[at + 1], &m[i].it[at], (size_t)(m[i].nit - at) * sizeof m[i].it[0]);
            m[i].nit++;
            memcpy(m[i].it[at].tag, tag, 4);
        }
        m[i].it[at].len = len;
        m[i].it[at].v = malloc(len ? len : 1);
        if (!m[i].it[at].v)
            abort();
        memcpy(m[i].it[at].v, io, len);
        attr_total += len;
        listed(i);
    } else if (r < 9) {
        err = oofs_attr_remove(&v, m[i].id, tag);
        st_arem++;
        if (err != (have ? 0 : OOFS_ENOENT)) {
            fail("an item's removal", err, have);
            return;
        }
        if (err)
            return;
        attr_total -= m[i].it[at].len;
        free(m[i].it[at].v);
        memmove(&m[i].it[at], &m[i].it[at + 1], (size_t)(m[i].nit - at - 1) * sizeof m[i].it[0]);
        m[i].nit--;
        listed(i);
    } else {
        err = oofs_attr_get(&v, m[i].id, tag, io, sizeof io, &got);
        st_aget++;
        if (err != (have ? 0 : OOFS_ENOENT) || (have && (got != m[i].it[at].len
                                                         || memcmp(io, m[i].it[at].v, got))))
            fail("an item's get", err, have);
        return;
    }
    check_attrs(i);
    check_one(i);
}

static void op_type(void)
{
    static const char *const types[4] = { "TEXT", "BINA", "mydb", "\0\0\0\0" };
    struct oofs_entry e;
    const uint8_t *t = (const uint8_t *)types[rnd(4)];
    int i = rand_live(), err;

    if (i < 0)
        return;
    err = oofs_get(&v, m[i].id, &e);
    if (!err) {
        memcpy(e.type, t, 4);
        err = oofs_set(&v, m[i].id, OOFS_SET_TYPE, &e);
    }
    st_type++;
    if (err) {
        fail("set a type", err, (long)m[i].id);
        return;
    }
    if (memcmp(m[i].type, t, 4)) {
        memcpy(m[i].type, t, 4);
        listed(i);
    }
    check_one(i);
}

/* ---- a run ---- */

static void run(unsigned long seed, int ns, unsigned long ops)
{
    struct oofs_mkfs_opts o;
    uint32_t r;

    seed_now = seed;
    ns_now = ns;
    rng = seed * 0x9E3779B97F4A7C15ULL + (uint64_t)ns;
    if (!rng)
        rng = 1;
    memset(ram.data, 0, (size_t)SECTORS * 512);
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    bs_now = seed % 3 == 0 ? 9 : seed % 3 == 1 ? 10 : 12;
    o.total_blocks = SECTORS >> (bs_now - 9);
    o.block_shift = (uint8_t)bs_now;
    o.node_shift = (uint8_t)ns;
    o.log_nodes = 16;
    o.name = (const uint8_t *)"Model";
    o.name_length = 5;
    if (oofs_mkfs(&v, &o) || oofs_mount(&v, 0)) {
        fail("mkfs and mount", 0, 0);
        return;
    }
    for (r = 0; r < (uint32_t)MAXE + 1; r++) {
        free(m[r].data);
        items_free((int)r);
    }
    memset(m, 0, sizeof m);
    data_total = 0;
    attr_total = 0;
    m[0].id = OOFS_ID_ROOT;
    m[0].kind = OOFS_KIND_FOLDER;
    m[0].live = 1;
    m[0].change = 1;
    nm = 1;
    m_next_id = OOFS_FIRST_ID;
    m_change = 1;
    m_files = m_folders = 0;
    for (step = 0; step < ops; step++) {
        r = rnd(100);
        if (r < 26)
            op_create();
        else if (r < 37)
            op_remove();
        else if (r < 46)
            op_rename();
        else if (r < 53)
            op_lookup();
        else if (r < 55)
            check_listing(rand_folder());
        else if (r < 75)
            op_write();
        else if (r < 83)
            op_read();
        else if (r < 89)
            op_truncate();
        else if (r < 98)
            op_attr();
        else
            op_type();
        if (v.cat.depth > st_depth)
            st_depth = v.cat.depth;
        if (v.ext.records > st_over)
            st_over = v.ext.records;
        if (step % 500 == 499)
            check_all();
        if (step % 1500 == 1499)
            fsck_clean();
    }
    check_all();
    fsck_clean();
    check_all();
    for (r = 0; r < (uint32_t)nm; r++)
        st_live += m[r].live;
    oofs_unmount(&v);
}

int main(int argc, char **argv)
{
    unsigned long seed = 1, runs = 3, ops = 3000, k;
    int ns_from = 11, ns_to = 13, ns, i;

    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-s"))
            seed = strtoul(argv[i + 1], 0, 0);
        else if (!strcmp(argv[i], "-r"))
            runs = strtoul(argv[i + 1], 0, 0);
        else if (!strcmp(argv[i], "-n"))
            ops = strtoul(argv[i + 1], 0, 0);
        else if (!strcmp(argv[i], "-N"))
            ns_from = ns_to = atoi(argv[i + 1]);
        else
            break;
    }
    if (i != argc || ns_from < 11 || ns_to > 13) {
        fprintf(stderr, "usage: model [-s seed] [-r runs] [-n ops] [-N node_shift]\n");
        return 2;
    }
    if (oofs_ramdev_init(&ram, SECTORS))
        return 2;
    for (k = 0; k < runs; k++)
        for (ns = ns_from; ns <= ns_to; ns++)
            run(seed + k, ns, ops);
    oofs_ramdev_free(&ram);
    printf("model: %lu runs x %d node sizes x %lu ops from seed %lu, %lu failures\n", runs, ns_to - ns_from + 1,
           ops, seed, fails);
    printf("model: create %lu ok %lu refused, remove %lu/%lu, rename %lu/%lu; deepest catalog %lu; %lu entries left\n",
           st_ok[0], st_err[0], st_ok[1], st_err[1], st_ok[2], st_err[2], st_depth, st_live);
    printf("model: %lu writes (%lu MiB), %lu reads, %lu truncates; most overflow records at once %lu\n", st_write,
           st_bytes >> 20, st_read, st_trunc, st_over);
    printf("model: items set %lu, removed %lu, read %lu; types set %lu\n", st_aset, st_arem, st_aget, st_type);
    return fails != 0;
}
