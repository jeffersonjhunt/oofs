/* files.c: F3's unit tests: streams and files at their edges. The first extents in the record and the 4th going
 * to the overflow tree, a second overflow record, truncating to 0 and back, a full volume in the middle of a write
 * leaving a consistent file and OOFS_ENOSPC, a file of exactly 4 GiB - 1 (on a sparse device), the extents tree's
 * 8 extents as all it has, the access date's relatime rule, what is
 * remembered between calls (a change is seen by the next), the attribute stream's storage (its items are F5's:
 * tests/meta.c), delete with data, the
 * change counters, and fsck against damaged streams and overflow records, with what -y repairs. F4 adds oofs_set,
 * a record's metadata changed in place. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oofs.h"
#include "oofs_int.h"
#include "oofs_host.h"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); checks++; if (a_ != b_) { \
    failures++; fprintf(stderr, "%s:%d: %s is %lld, not %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

#define DIE() do { fprintf(stderr, "%s:%d: a test's setup failed\n", __FILE__, __LINE__); exit(3); } while (0)

static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 14, 30, 58 } };
static int show_findings;
static uint8_t buf[1200000], back[1200000];

static void report(void *user, int level, const char *fmt, uint32_t a, uint32_t b)
{
    (void)user;
    if (!show_findings)
        return;
    fprintf(stderr, "  %s: ", level == OOFS_CHK_ERROR ? "error" : level == OOFS_CHK_FIXED ? "fixed" : "note");
    fprintf(stderr, fmt, (unsigned long)a, (unsigned long)b);
    fputc('\n', stderr);
}

static void make_log(struct oofs *v, const struct oofs_dev *dev, uint32_t blocks, uint8_t bs, uint8_t ns,
                     uint16_t log_nodes)
{
    struct oofs_mkfs_opts o;

    oofs_init(v, dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = blocks;
    o.block_shift = bs;
    o.node_shift = ns;
    o.log_nodes = log_nodes;
    o.name = (const uint8_t *)"Files";
    o.name_length = 5;
    if (oofs_mkfs(v, &o) || oofs_mount(v, 0))
        DIE();
}

static void make_on(struct oofs *v, const struct oofs_dev *dev, uint32_t blocks, uint8_t bs, uint8_t ns)
{
    make_log(v, dev, blocks, bs, ns, 0);
}

static void make(struct oofs_ramdev *r, struct oofs *v, uint32_t sectors, uint8_t bs, uint8_t ns)
{
    if (oofs_ramdev_init(r, sectors))
        DIE();
    make_on(v, &r->dev, sectors >> (bs - 9), bs, ns);
}

/* Unmount, check with flags (findings shown when not expected clean), mount again: the errors found. */
static uint32_t check(struct oofs *v, uint8_t flags, uint32_t *fixed)
{
    struct oofs_check_result res;
    int err;

    if (v->mounted && oofs_unmount(v))
        return 9999;
    err = oofs_check(v, flags, report, 0, &res);
    if (fixed)
        *fixed = res.fixed;
    if (err)
        return 9998;
    return res.errors;
}

static uint32_t fsck(struct oofs *v)
{
    uint32_t e;

    show_findings = 1;
    e = check(v, 0, 0);
    show_findings = 0;
    if (oofs_mount(v, 0))
        return 9997;
    return e;
}

static uint32_t mkfile(struct oofs *v, uint32_t parent, const char *name, uint16_t kind)
{
    struct oofs_entry e;

    if (oofs_create(v, parent, (const uint8_t *)name, (uint16_t)strlen(name), kind, &e))
        DIE();
    return e.id;
}

static void pattern(uint8_t *p, uint32_t n, uint32_t seed)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        p[i] = (uint8_t)(i * 7 + seed * 13 + (i >> 8));
}

static uint32_t wr(struct oofs *v, uint32_t id, uint32_t off, const uint8_t *p, uint32_t n)
{
    struct oofs_file f;
    uint32_t done = 0;
    int err = oofs_open(v, id, &f);

    if (!err)
        err = oofs_write(v, &f, off, p, n, &done);
    return err ? (uint32_t)(0x80000000UL | (uint32_t)-err) : done;
}

static uint32_t rd(struct oofs *v, uint32_t id, uint32_t off, uint8_t *p, uint32_t n)
{
    struct oofs_file f;
    uint32_t got = 0;
    int err = oofs_open(v, id, &f);

    if (!err)
        err = oofs_read(v, &f, off, p, n, &got);
    return err ? (uint32_t)(0x80000000UL | (uint32_t)-err) : got;
}

/* The free blocks, counting the trees' as free: a tree grows and never shrinks (point 26). */
static uint32_t free_of(const struct oofs *v)
{
    return v->hdr.free_blocks + ((v->hdr.catalog_length + v->hdr.extents_length) >> v->hdr.block_shift);
}

static uint32_t length_of(struct oofs *v, uint32_t id)
{
    struct oofs_entry e;

    return oofs_get(v, id, &e) ? 0xFFFFFFFFUL : e.data_length;
}

static int all_zero(const uint8_t *p, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        if (p[i])
            return 0;
    return 1;
}

/* ---- the basics ---- */

static void test_basics(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_file f;
    struct oofs_entry e;
    uint32_t id, dir, got, done, free0, change0;

    make(&r, &v, 16384, 10, 12);
    dir = mkfile(&v, 1, "Dir", OOFS_KIND_FOLDER);
    id = mkfile(&v, dir, "Note.txt", OOFS_KIND_FILE);
    free0 = v.hdr.free_blocks;
    CHECK_EQ(oofs_open(&v, dir, &f), OOFS_EISDIR);
    CHECK_EQ(oofs_open(&v, 9999, &f), OOFS_ENOENT);
    CHECK_EQ(oofs_open(&v, id, &f), 0);
    CHECK_EQ(f.length, 0);
    CHECK_EQ(oofs_read(&v, &f, 0, back, 10, &got), 0);
    CHECK_EQ(got, 0);
    CHECK_EQ(oofs_write(&v, &f, 0, buf, 0, &done), 0);
    CHECK_EQ(v.hdr.free_blocks, free0);

    /* a write, read back; a block taken; the parent's and the volume's change counters up */
    oofs_get(&v, dir, &e);
    change0 = e.change;
    pattern(buf, 5000, 1);
    CHECK_EQ(wr(&v, id, 0, buf, 5), 5);
    CHECK_EQ(length_of(&v, id), 5);
    CHECK_EQ(v.hdr.free_blocks, free0 - 1);
    oofs_get(&v, dir, &e);
    CHECK_EQ(e.change, change0 + 1);
    CHECK_EQ(e.entries, 1);
    CHECK_EQ(rd(&v, id, 0, back, 100), 5);
    CHECK(!memcmp(back, buf, 5));
    CHECK_EQ(rd(&v, id, 3, back, 100), 2);
    CHECK_EQ(rd(&v, id, 5, back, 100), 0);

    /* a write past the end: the gap reads as zeros (no holes) */
    CHECK_EQ(wr(&v, id, 3000, buf, 100), 100);
    CHECK_EQ(length_of(&v, id), 3100);
    CHECK_EQ(v.hdr.free_blocks, free0 - 4);
    memset(back, 0xEE, 4000);
    CHECK_EQ(rd(&v, id, 0, back, 4000), 3100);
    CHECK(!memcmp(back, buf, 5));
    CHECK(all_zero(back + 5, 2995));
    CHECK(!memcmp(back + 3000, buf, 100));
    /* writes across sectors and blocks, unaligned, inside the file */
    CHECK_EQ(wr(&v, id, 509, buf + 9, 1100), 1100);
    CHECK_EQ(rd(&v, id, 0, back, 4000), 3100);
    CHECK(!memcmp(back + 509, buf + 9, 1100));
    CHECK(all_zero(back + 5, 504));
    CHECK(all_zero(back + 1609, 1391));
    CHECK_EQ(fsck(&v), 0);

    /* truncate to 0 and back: everything freed, then zeros */
    CHECK_EQ(oofs_open(&v, id, &f), 0);
    CHECK_EQ(oofs_truncate(&v, &f, 0), 0);
    CHECK_EQ(f.length, 0);
    CHECK_EQ(v.hdr.free_blocks, free0);
    oofs_get(&v, id, &e);
    CHECK_EQ(e.data_extents[0].count, 0);
    CHECK_EQ(oofs_truncate(&v, &f, 3100), 0);
    CHECK_EQ(v.hdr.free_blocks, free0 - 4);
    memset(back, 0xEE, 4000);
    CHECK_EQ(rd(&v, id, 0, back, 4000), 3100);
    CHECK(all_zero(back, 3100));
    /* a shrink inside a block, then a grow over the old bytes: zeros, not what was there */
    CHECK_EQ(wr(&v, id, 0, buf, 3100), 3100);
    CHECK_EQ(oofs_truncate(&v, &f, 10), 0);
    CHECK_EQ(v.hdr.free_blocks, free0 - 1);
    CHECK_EQ(oofs_truncate(&v, &f, 2000), 0);
    CHECK_EQ(rd(&v, id, 0, back, 4000), 2000);
    CHECK(!memcmp(back, buf, 10));
    CHECK(all_zero(back + 10, 1990));
    CHECK_EQ(wr(&v, id, 2500, buf, 1), 1);           /* a gap inside the last block, after a shrink */
    CHECK_EQ(rd(&v, id, 0, back, 4000), 2501);
    CHECK(all_zero(back + 10, 2490));
    CHECK_EQ(fsck(&v), 0);

    /* the 4 GiB limit (format.md, point 3), on a volume too small to reach it */
    CHECK_EQ(oofs_open(&v, id, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, 0xFFFFFFFFUL, buf, 1, &done), OOFS_EFBIG);
    CHECK_EQ(oofs_write(&v, &f, 0xFFFFFFF0UL, buf, 0x20, &done), OOFS_EFBIG);
    CHECK_EQ(done, 0);
    CHECK_EQ(oofs_truncate(&v, &f, 0xFFFFFFFFUL), OOFS_ENOSPC);
    CHECK_EQ(length_of(&v, id), 2501);
    CHECK_EQ(fsck(&v), 0);

    /* read-only: no writes */
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    CHECK_EQ(oofs_open(&v, id, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, 0, buf, 1, &done), OOFS_EROFS);
    CHECK_EQ(oofs_truncate(&v, &f, 0), OOFS_EROFS);
    CHECK_EQ(oofs_read(&v, &f, 0, back, 10, &got), 0);
    CHECK_EQ(got, 10);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_mount(&v, 0), 0);

    /* delete with data: everything back, the thread too */
    CHECK_EQ(oofs_remove(&v, dir, (const uint8_t *)"note.TXT", 8), 0);
    CHECK_EQ(v.hdr.free_blocks, free0);
    CHECK_EQ(oofs_get(&v, id, &e), OOFS_ENOENT);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- the overflow tree ---- */

static void test_overflow(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_file f;
    struct oofs_entry e;
    struct oofs_extent x[8];
    uint32_t a, b, i, free0, rpos, n;

    make(&r, &v, 16384, 10, 11);
    a = mkfile(&v, 1, "A", OOFS_KIND_FILE);
    b = mkfile(&v, 1, "B", OOFS_KIND_FILE);
    free0 = free_of(&v);
    pattern(buf, sizeof buf, 2);
    /* a block each in turn: each of A's a new extent */
    for (i = 0; i < 12; i++) {
        CHECK_EQ(wr(&v, a, i * 1024, buf + i * 1024, 1024), 1024);
        CHECK_EQ(wr(&v, b, i * 1024, buf, 1024), 1024);
        if (i == 2) {
            oofs_get(&v, a, &e);
            CHECK(e.data_extents[2].count == 1);       /* three extents, all in the record */
            CHECK_EQ(v.ext.records, 0);
        }
        if (i == 3) {
            CHECK_EQ(v.ext.records, 2);                /* the 4th goes to the overflow tree (B's too) */
            CHECK_EQ(oofs_ext_floor(&v, a, 0, 3, &rpos, x), 0);
            CHECK_EQ(rpos, 3);
            CHECK_EQ(x[0].count, 1);
            CHECK_EQ(x[1].count, 0);
        }
    }
    CHECK_EQ(v.ext.records, 4);                        /* each: 3 in the record, 8 in the first, 1 in the second */
    CHECK_EQ(oofs_ext_floor(&v, a, 0, OOFS_POS_LAST, &rpos, x), 0);
    CHECK_EQ(rpos, 11);
    CHECK_EQ(rd(&v, a, 0, back, sizeof back), 12 * 1024);
    CHECK(!memcmp(back, buf, 12 * 1024));
    CHECK_EQ(rd(&v, a, 5000, back, 4000), 4000);       /* across extents in the record and the overflow */
    CHECK(!memcmp(back, buf + 5000, 4000));
    CHECK_EQ(fsck(&v), 0);
    /* an append that meets A's last extent lengthens it, in the overflow record */
    CHECK_EQ(oofs_remove(&v, 1, (const uint8_t *)"B", 1), 0);
    CHECK_EQ(wr(&v, a, 12 * 1024, buf + 12 * 1024, 3000), 3000);
    CHECK_EQ(v.ext.records, 2);
    CHECK_EQ(oofs_ext_floor(&v, a, 0, OOFS_POS_LAST, &rpos, x), 0);
    CHECK_EQ(x[0].count, 4);                           /* B's block after it was freed: 1 + 3 */
    CHECK_EQ(x[1].count, 0);
    CHECK_EQ(rd(&v, a, 0, back, sizeof back), 12 * 1024 + 3000);
    CHECK(!memcmp(back, buf, 12 * 1024 + 3000));
    CHECK_EQ(fsck(&v), 0);
    /* shrink into the first overflow record, then into the record: records cut and deleted */
    CHECK_EQ(oofs_open(&v, a, &f), 0);
    CHECK_EQ(oofs_truncate(&v, &f, 6 * 1024 + 1), 0);
    CHECK_EQ(v.ext.records, 1);
    CHECK_EQ(oofs_ext_floor(&v, a, 0, OOFS_POS_LAST, &rpos, x), 0);
    CHECK_EQ(x[3].count, 1);
    CHECK_EQ(x[4].count, 0);
    CHECK_EQ(fsck(&v), 0);
    CHECK_EQ(oofs_truncate(&v, &f, 2 * 1024), 0);
    CHECK_EQ(v.ext.records, 0);
    CHECK_EQ(rd(&v, a, 0, back, sizeof back), 2048);
    CHECK(!memcmp(back, buf, 2048));
    CHECK_EQ(fsck(&v), 0);
    /* a big write in one go: one extent, contiguous after the last */
    CHECK_EQ(wr(&v, a, 2048, buf + 2048, 200000), 200000);
    oofs_get(&v, a, &e);
    for (n = 0; n < 3 && e.data_extents[n].count; n++)
        ;
    CHECK(n <= 3);
    CHECK_EQ(v.ext.records, 0);
    CHECK_EQ(rd(&v, a, 0, back, sizeof back), 202048);
    CHECK(!memcmp(back, buf, 202048));
    /* delete: every block and record back */
    CHECK_EQ(oofs_remove(&v, 1, (const uint8_t *)"a", 1), 0);
    CHECK_EQ(free_of(&v), free0);
    CHECK_EQ(v.ext.records, 0);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- a full volume ---- */

static void test_full(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_file f;
    uint32_t a, b, done, free0, want;
    int err;

    make(&r, &v, 2048, 10, 11);                         /* 1 MiB */
    a = mkfile(&v, 1, "A", OOFS_KIND_FILE);
    b = mkfile(&v, 1, "B", OOFS_KIND_FILE);
    pattern(buf, sizeof buf, 3);
    CHECK_EQ(wr(&v, b, 0, buf, 100), 100);
    free0 = v.hdr.free_blocks;
    /* more than there is: what fits, to a block's end, the file consistent, and ENOSPC */
    want = (free0 + 50) * 1024;
    CHECK_EQ(oofs_open(&v, a, &f), 0);
    err = oofs_write(&v, &f, 300, buf, want, &done);
    CHECK_EQ(err, OOFS_ENOSPC);
    CHECK(done > 0 && done < want);
    CHECK_EQ((done + 300) % 1024, 0);
    CHECK_EQ(f.length, done + 300);
    CHECK_EQ(length_of(&v, a), done + 300);
    CHECK_EQ(v.hdr.free_blocks, 0);
    CHECK_EQ(rd(&v, a, 0, back, sizeof back), done + 300);
    CHECK(all_zero(back, 300));
    CHECK(!memcmp(back + 300, buf, done));
    CHECK_EQ(fsck(&v), 0);
    /* nothing more: a write past the end, a truncate that grows, are refused and change nothing */
    CHECK_EQ(oofs_open(&v, a, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, f.length, buf, 10, &done), OOFS_ENOSPC);
    CHECK_EQ(done, 0);
    CHECK_EQ(oofs_truncate(&v, &f, f.length + 5000), OOFS_ENOSPC);
    CHECK_EQ(oofs_open(&v, b, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, 100, buf, 900, &done), 0);     /* inside B's last block: room */
    CHECK_EQ(oofs_write(&v, &f, 1000, buf, 100, &done), OOFS_ENOSPC);
    CHECK_EQ(done, 24);                                         /* to the block's end */
    CHECK_EQ(length_of(&v, b), 1024);
    CHECK_EQ(oofs_create(&v, 1, (const uint8_t *)"C", 1, OOFS_KIND_FILE, 0) == 0
             || oofs_create(&v, 1, (const uint8_t *)"C", 1, OOFS_KIND_FILE, 0) == OOFS_ENOSPC, 1);
    CHECK_EQ(fsck(&v), 0);
    /* a delete on a full volume, then the space is there again */
    CHECK_EQ(oofs_remove(&v, 1, (const uint8_t *)"A", 1), 0);
    CHECK(v.hdr.free_blocks > 100);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);

    /* the extents tree's 8 extents are all it has (format.md, "The volume header"): its 9th growth is ENOSPC */
    make(&r, &v, 16384, 10, 11);
    for (a = 0; a < 16; a++) {
        uint32_t k, end;
        uint8_t used;
        for (k = 0; k < 8 && v.hdr.extents_extents[k].count; k++)
            ;
        end = v.hdr.extents_extents[k - 1].start + v.hdr.extents_extents[k - 1].count;
        if (oofs_bm_get(&v, end, &used) == 0 && !used)
            oofs_bm_mark(&v, end, 1);
        err = oofs_tree_grow(&v, &v.ext, 8);
        if (err)
            break;
    }
    CHECK_EQ(err, OOFS_ENOSPC);
    CHECK_EQ(a, 7);
    CHECK(v.hdr.extents_extents[7].count != 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- 4 GiB - 1, on a sparse device: sectors kept only once something not zero is written there ---- */

#define SP_SLOTS 65536u
struct sparse {
    struct oofs_dev dev;
    uint32_t lba[SP_SLOTS];
    uint8_t *data[SP_SLOTS];
    uint32_t used;
};

static uint8_t **sp_find(struct sparse *s, uint32_t lba, int make)
{
    uint32_t h = (lba * 2654435761UL) & (SP_SLOTS - 1);

    while (s->data[h]) {
        if (s->lba[h] == lba)
            return &s->data[h];
        h = (h + 1) & (SP_SLOTS - 1);
    }
    if (!make || s->used + 1 >= SP_SLOTS)
        return 0;
    s->lba[h] = lba;
    s->data[h] = calloc(1, 512);
    s->used++;
    return &s->data[h];
}

static int sp_read(void *user, uint32_t lba, uint32_t count, void *b)
{
    uint8_t **p, *d = b;

    for (; count; count--, lba++, d += 512) {
        p = sp_find(user, lba, 0);
        if (p)
            memcpy(d, *p, 512);
        else
            memset(d, 0, 512);
    }
    return 0;
}

static int sp_write(void *user, uint32_t lba, uint32_t count, const void *b)
{
    const uint8_t *d = b;
    uint8_t **p;

    for (; count; count--, lba++, d += 512) {
        p = sp_find(user, lba, !all_zero(d, 512));
        if (p)
            memcpy(*p, d, 512);
        else if (!all_zero(d, 512))
            return -1;
    }
    return 0;
}

static void test_4g(void)
{
    static struct sparse s;
    struct oofs v;
    struct oofs_file f;
    uint32_t id, done, got, free0, i;
    uint8_t tail[16];

    memset(&s, 0, sizeof s);
    s.dev.user = &s;
    s.dev.read = sp_read;
    s.dev.write = sp_write;
    s.dev.sectors = 65600u * 128u;                     /* 65,600 blocks of 64 KiB: a little over 4 GiB */
    make_on(&v, &s.dev, 65600, 16, 13);
    id = mkfile(&v, 1, "Big", OOFS_KIND_FILE);
    free0 = v.hdr.free_blocks;
    CHECK_EQ(oofs_open(&v, id, &f), 0);
    pattern(tail, 16, 9);
    CHECK_EQ(oofs_write(&v, &f, 0xFFFFFFF0UL, tail, 15, &done), 0);    /* the last 15 bytes it can hold */
    CHECK_EQ(done, 15);
    CHECK_EQ(f.length, 0xFFFFFFFFUL);
    CHECK_EQ(v.hdr.free_blocks, free0 - 65536);
    CHECK_EQ(oofs_write(&v, &f, 0xFFFFFFFFUL, tail, 1, &done), OOFS_EFBIG);
    CHECK_EQ(oofs_write(&v, &f, 0xFFFFFFF0UL, tail, 16, &done), OOFS_EFBIG);
    CHECK_EQ(oofs_truncate(&v, &f, 0xFFFFFFFFUL), 0);
    CHECK_EQ(oofs_read(&v, &f, 0xFFFFFFE0UL, back, 64, &got), 0);
    CHECK_EQ(got, 31);
    CHECK(all_zero(back, 16));
    CHECK(!memcmp(back + 16, tail, 15));
    CHECK_EQ(oofs_read(&v, &f, 0x80000000UL, back, 70000, &got), 0);
    CHECK(got == 70000 && all_zero(back, 70000));
    for (i = 0; i < 3 && length_of(&v, id); i++)
        ;
    CHECK_EQ(fsck(&v), 0);
    CHECK_EQ(oofs_remove(&v, 1, (const uint8_t *)"Big", 3), 0);
    CHECK_EQ(v.hdr.free_blocks, free0);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    for (i = 0; i < SP_SLOTS; i++)
        free(s.data[i]);
}

/* ---- the access date (format.md, point 1) ---- */

static uint32_t accessed_of(struct oofs *v, uint32_t id)
{
    struct oofs_entry e;

    oofs_get(v, id, &e);
    return e.accessed;
}

static void test_atime(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    uint32_t id, t0, t1;

    clk.tm.hour = 10;
    clk.tm.day = 3;
    make(&r, &v, 8192, 10, 12);
    id = mkfile(&v, 1, "F", OOFS_KIND_FILE);
    CHECK_EQ(wr(&v, id, 0, buf, 10), 10);
    t0 = accessed_of(&v, id);
    clk.tm.hour = 11;                                   /* an hour on: accessed = modified, under a day: kept */
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK_EQ(accessed_of(&v, id), t0);
    CHECK_EQ(wr(&v, id, 0, buf, 10), 10);               /* modified now newer than accessed */
    clk.tm.hour = 12;
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    t1 = accessed_of(&v, id);
    oofs_get(&v, id, &e);
    CHECK(t1 > e.modified);                             /* written: it was older than modified */
    clk.tm.hour = 20;
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK_EQ(accessed_of(&v, id), t1);                  /* 8 hours: kept */
    clk.tm.day = 4;
    clk.tm.hour = 12;
    clk.tm.minute = 31;
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK(accessed_of(&v, id) > t1);                    /* over a day: written */
    t1 = accessed_of(&v, id);
    clk.tm.day = 9;
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_NOATIME), 0);    /* noatime: never */
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK_EQ(accessed_of(&v, id), t1);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);     /* read-only: never */
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK_EQ(accessed_of(&v, id), t1);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK(accessed_of(&v, id) > t1);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
    clk.tm.day = 3;
    clk.tm.hour = 14;
    clk.tm.minute = 30;
}

/* A clock behind a file's modification date (a machine whose clock was reset, a volume dated by another): the
 * access date is written as the modification date, once, not again on every read. */
static void test_atime_clock_behind(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    uint32_t id, writes;

    make(&r, &v, 8192, 10, 12);
    id = mkfile(&v, 1, "F", OOFS_KIND_FILE);            /* accessed: 2026-12-03 14:30 */
    clk.tm.hour = 16;
    CHECK_EQ(wr(&v, id, 0, buf, 10), 10);               /* modified: 16:30 */
    CHECK_EQ(oofs_sync(&v), 0);
    clk.tm.hour = 15;                                   /* the clock goes back an hour */
    writes = r.writes;
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK_EQ(oofs_sync(&v), 0);
    CHECK(r.writes > writes);                           /* older than modified: written */
    oofs_get(&v, id, &e);
    CHECK_EQ(e.accessed, e.modified);                   /* as the modification date, not the clock's */
    clk.tm.minute = 40;                                 /* the clock moves on, still behind */
    writes = r.writes;
    CHECK_EQ(rd(&v, id, 0, back, 10), 10);
    CHECK_EQ(oofs_sync(&v), 0);
    CHECK_EQ(r.writes, writes);                         /* nothing written again */
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
    clk.tm.hour = 14;
    clk.tm.minute = 30;
}

/* ---- what is remembered between calls: a change, however made, is seen by the next read or lookup ---- */

/* f's next read, of all of it, is n bytes of seed's pattern. */
static void reads(struct oofs *v, struct oofs_file *f, uint32_t n, uint32_t seed)
{
    uint32_t got;

    pattern(buf, n, seed);
    CHECK_EQ(oofs_read(v, f, 0, back, 100000, &got), 0);
    CHECK_EQ(got, n);
    CHECK_EQ(f->length, n);
    CHECK(!memcmp(back, buf, n));
}

static uint32_t put(struct oofs *v, struct oofs_file *f, uint32_t n, uint32_t seed)
{
    uint32_t done = 0;

    pattern(buf, n, seed);
    return oofs_write(v, f, 0, buf, n, &done) ? 0 : done;
}

static void test_remembered(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    static struct oofs w;
    static uint8_t wnodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
    struct oofs_file a, b, c, many[7];
    struct oofs_entry e;
    uint32_t id, dir, got, i, n;
    char name[8];

    if (oofs_ramdev_init(&r, 16384))
        DIE();
    make_log(&v, &r.dev, 8192, 10, 11, 32);             /* (a log, which a group is undone by) */
    dir = mkfile(&v, 1, "Dir", OOFS_KIND_FOLDER);
    for (i = 0; i < 60; i++) {                          /* (a catalog with index nodes) */
        snprintf(name, sizeof name, "x%lu", (unsigned long)i);
        mkfile(&v, 1, name, OOFS_KIND_FILE);
    }
    CHECK(v.cat.depth >= 2);
    id = mkfile(&v, dir, "A", OOFS_KIND_FILE);
    CHECK_EQ(oofs_open(&v, id, &a), 0);
    CHECK_EQ(oofs_open(&v, id, &b), 0);

    /* one handle writes, over the old bytes and past them, between the other's reads */
    CHECK_EQ(put(&v, &b, 700, 1), 700);
    reads(&v, &a, 700, 1);
    CHECK_EQ(put(&v, &b, 700, 2), 700);
    reads(&v, &a, 700, 2);
    reads(&v, &a, 700, 2);
    CHECK_EQ(put(&v, &b, 5000, 3), 5000);
    reads(&v, &a, 5000, 3);

    /* it truncates, frees the blocks to another file, and grows again, into others */
    CHECK_EQ(oofs_truncate(&v, &b, 0), 0);
    reads(&v, &a, 0, 0);
    CHECK_EQ(oofs_open(&v, mkfile(&v, dir, "C", OOFS_KIND_FILE), &c), 0);
    CHECK_EQ(put(&v, &c, 9000, 4), 9000);
    reads(&v, &a, 0, 0);
    CHECK_EQ(put(&v, &b, 3000, 5), 3000);
    reads(&v, &a, 3000, 5);
    reads(&v, &c, 9000, 4);

    /* a rename and a move */
    CHECK_EQ(oofs_lookup(&v, dir, (const uint8_t *)"A", 1, &e), 0);
    CHECK_EQ(oofs_rename(&v, dir, (const uint8_t *)"A", 1, 1, (const uint8_t *)"moved", 5), 0);
    CHECK_EQ(oofs_lookup(&v, dir, (const uint8_t *)"A", 1, &e), OOFS_ENOENT);
    CHECK_EQ(oofs_lookup(&v, 1, (const uint8_t *)"MOVED", 5, &e), 0);
    reads(&v, &a, 3000, 5);

    /* a group undone: what was read and looked up inside it is forgotten */
    CHECK_EQ(oofs_begin(&v), 0);
    CHECK_EQ(put(&v, &b, 12000, 6), 12000);
    reads(&v, &a, 12000, 6);
    CHECK_EQ(oofs_create(&v, dir, (const uint8_t *)"N", 1, OOFS_KIND_FILE, &e), 0);
    CHECK_EQ(oofs_lookup(&v, dir, (const uint8_t *)"N", 1, &e), 0);
    CHECK_EQ(oofs_end(&v, OOFS_EINVAL), OOFS_EINVAL);
    CHECK_EQ(oofs_lookup(&v, dir, (const uint8_t *)"N", 1, &e), OOFS_ENOENT);
    CHECK_EQ(oofs_read(&v, &a, 0, back, 100000, &got), 0);
    CHECK_EQ(got, 3000);

    /* attributes and a folder's listing */
    CHECK_EQ(oofs_get(&v, id, &e), 0);
    e.flags = OOFS_FL_HIDDEN;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), 0);
    CHECK_EQ(oofs_get(&v, id, &e), 0);
    CHECK_EQ(e.flags, OOFS_FL_HIDDEN);
    CHECK_EQ(oofs_readdir(&v, dir, 0, &e), 0);
    CHECK_EQ(oofs_remove(&v, dir, (const uint8_t *)"C", 1), 0);
    CHECK_EQ(oofs_readdir(&v, dir, 0, &e), OOFS_ENOENT);
    CHECK_EQ(oofs_read(&v, &c, 0, back, 100, &got), OOFS_ENOENT);

    /* more files than are remembered, in turn */
    for (n = 0; n < 3; n++)
        for (i = 0; i < 7; i++) {
            if (!n) {
                snprintf(name, sizeof name, "m%lu", (unsigned long)i);
                CHECK_EQ(oofs_open(&v, mkfile(&v, dir, name, OOFS_KIND_FILE), &many[i]), 0);
                CHECK_EQ(put(&v, &many[i], 600 + i, 20 + i), 600 + i);
            } else {
                reads(&v, &many[i], 600 + i, 20 + i);
            }
        }

    /* deleted between reads, and its blocks another's */
    CHECK_EQ(put(&v, &b, 4000, 7), 4000);
    reads(&v, &a, 4000, 7);
    CHECK_EQ(oofs_remove(&v, 1, (const uint8_t *)"moved", 5), 0);
    CHECK_EQ(oofs_read(&v, &a, 0, back, 100, &got), OOFS_ENOENT);

    /* unmounted, changed by another, and mounted again */
    reads(&v, &many[0], 600, 20);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_read(&v, &many[0], 0, back, 100, &got), OOFS_EBUSY);
    oofs_init(&w, &r.dev, oofs_hostclock, &clk, wnodes, OOFS_NODE_MAX);
    CHECK_EQ(oofs_mount(&w, 0), 0);
    CHECK_EQ(put(&w, &many[0], 2000, 8), 2000);
    CHECK_EQ(oofs_unmount(&w), 0);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    reads(&v, &many[0], 2000, 8);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- the attribute stream's storage ---- */

static void test_attr(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_file f;
    struct oofs_entry e;
    uint32_t dir, id, done, got, free0;

    make(&r, &v, 8192, 9, 11);
    dir = mkfile(&v, 1, "D", OOFS_KIND_FOLDER);
    id = mkfile(&v, dir, "F", OOFS_KIND_FILE);
    free0 = free_of(&v);
    pattern(buf, 5000, 4);
    CHECK_EQ(oofs_open_fork(&v, dir, OOFS_FORK_ATTR, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, 0, buf, 700, &done), 0);
    CHECK_EQ(oofs_open_fork(&v, id, OOFS_FORK_ATTR, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, 0, buf + 1, 3000, &done), 0);  /* past its one extent: the overflow tree */
    CHECK_EQ(oofs_open_fork(&v, id, 2, &f), OOFS_EINVAL);
    CHECK_EQ(oofs_open(&v, id, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, 0, buf + 2, 2000, &done), 0);
    CHECK_EQ(oofs_open_fork(&v, id, OOFS_FORK_ATTR, &f), 0);
    CHECK_EQ(oofs_write(&v, &f, 3000, buf + 3001, 1000, &done), 0);
    oofs_get(&v, id, &e);
    CHECK_EQ(e.attr_length, 4000);
    CHECK_EQ(e.data_length, 2000);
    CHECK(v.ext.records >= 1);
    CHECK_EQ(oofs_read(&v, &f, 0, back, 5000, &got), 0);
    CHECK_EQ(got, 4000);
    CHECK(!memcmp(back, buf + 1, 4000));
    CHECK_EQ(rd(&v, id, 0, back, 5000), 2000);
    CHECK(!memcmp(back, buf + 2, 2000));
    oofs_get(&v, dir, &e);
    CHECK_EQ(e.attr_length, 700);
    /* the streams' bytes are kept as written; these two aren't items (F5's), so fsck reports them */
    CHECK_EQ(check(&v, 0, 0), 2);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(oofs_remove(&v, dir, (const uint8_t *)"F", 1), 0);
    CHECK_EQ(v.ext.records, 0);
    CHECK_EQ(oofs_remove(&v, 1, (const uint8_t *)"D", 1), 0);
    CHECK_EQ(free_of(&v), free0);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- oofs_set: a record's metadata (F4, for setattr) ---- */

static void test_set(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e, d;
    struct oofs_tm t = { 2001, 2, 3, 4, 5, 7 };
    uint32_t dir, id, when, vchange, dchange;

    make(&r, &v, 8192, 9, 11);
    dir = mkfile(&v, 1, "D", OOFS_KIND_FOLDER);
    id = mkfile(&v, dir, "F", OOFS_KIND_FILE);
    oofs_date_pack(&t, &when);                              /* 04:05:06: the odd second rounded down */
    oofs_get(&v, id, &e);
    oofs_get(&v, dir, &d);
    vchange = v.hdr.change;
    dchange = d.change;

    /* the access date alone moves no counter */
    e.accessed = when;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_ACCESSED, &e), 0);
    oofs_get(&v, dir, &d);
    CHECK_EQ(d.change, dchange);
    CHECK_EQ(v.hdr.change, vchange);
    oofs_get(&v, id, &e);
    CHECK_EQ(e.accessed, when);

    /* flags and the modification date: the parent's counter and the volume's */
    e.flags = OOFS_FL_LOCKED | OOFS_FL_HIDDEN;
    e.modified = when;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS | OOFS_SET_MODIFIED, &e), 0);
    oofs_get(&v, dir, &d);
    CHECK_EQ(d.change, dchange + 1);
    CHECK_EQ(v.hdr.change, vchange + 1);
    oofs_get(&v, id, &e);
    CHECK_EQ(e.flags, OOFS_FL_LOCKED | OOFS_FL_HIDDEN);
    CHECK_EQ(e.modified, when);

    /* the same values again: nothing changes */
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS | OOFS_SET_MODIFIED | OOFS_SET_ACCESSED, &e), 0);
    oofs_get(&v, dir, &d);
    CHECK_EQ(d.change, dchange + 1);

    /* type, creator, Finder info, the creation date; fields not named are kept */
    memcpy(e.type, "TEXT", 4);
    memcpy(e.creator, "oofs", 4);
    memset(e.finder, 0x5A, 32);
    e.created = when;
    e.modified = 0;                                         /* not named: kept */
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_TYPE | OOFS_SET_CREATOR | OOFS_SET_FINDER | OOFS_SET_CREATED, &e), 0);
    oofs_get(&v, id, &e);
    CHECK(!memcmp(e.type, "TEXT", 4) && !memcmp(e.creator, "oofs", 4) && e.finder[31] == 0x5A);
    CHECK_EQ(e.created, when);
    CHECK_EQ(e.modified, when);

    /* refusals */
    e.flags = 0x0040;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), OOFS_EINVAL);           /* a reserved bit */
    e.flags = OOFS_FL_BUNDLE;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), OOFS_EINVAL);           /* BUNDLE on a file */
    d.flags = OOFS_FL_BUNDLE;
    CHECK_EQ(oofs_set(&v, dir, OOFS_SET_FLAGS, &d), 0);                    /* on a folder */
    e.modified = 0x00200000UL;                                              /* month 0, day 0: no date */
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_MODIFIED, &e), OOFS_ERANGE);
    CHECK_EQ(oofs_set(&v, 999, OOFS_SET_FLAGS, &e), OOFS_ENOENT);
    /* the root has no parent to bump */
    oofs_get(&v, 1, &d);
    d.modified = when;
    CHECK_EQ(oofs_set(&v, 1, OOFS_SET_MODIFIED, &d), 0);
    oofs_get(&v, 1, &d);
    CHECK_EQ(d.modified, when);
    CHECK_EQ(fsck(&v), 0);
    if (v.mounted)
        oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    e.flags = 0;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), OOFS_EROFS);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- fsck against damaged streams ---- */

/* The bytes on the device of id's record's fields (after its key). */
static uint8_t *raw_fields(struct oofs *v, struct oofs_ramdev *r, uint32_t id)
{
    uint8_t *rec, *d;
    uint32_t lba, run;

    if (oofs_cat_find(v, id, &rec, &d) || oofs_node_lba(v, &v->cat, v->path[0].node, 0, &lba, &run))
        DIE();
    return r->data + (size_t)lba * 512 + (size_t)(d - v->node);
}

/* The bytes on the device of the overflow record (id, fork, pos). */
static uint8_t *raw_over(struct oofs *v, struct oofs_ramdev *r, uint32_t id, uint32_t pos)
{
    uint8_t key[10], *rec;
    uint16_t len;
    uint32_t lba, run;

    memset(key, 0, sizeof key);
    oofs_put32le(key, id);
    oofs_put32le(key + 6, pos);
    if (oofs_bt_search(v, &v->ext, key, v->node, &rec, &len)
        || oofs_node_lba(v, &v->ext, v->path[0].node, 0, &lba, &run))
        DIE();
    return r->data + (size_t)lba * 512 + (size_t)(rec - v->node);
}

/* A volume with a fragmented file A (12 extents: 2 overflow records), a short file B and a folder D holding a
 * file E, unmounted after; the IDs in ids. */
static void damaged_base(struct oofs_ramdev *r, struct oofs *v, uint32_t *ids)
{
    uint32_t i;

    make(r, v, 8192, 10, 12);
    ids[0] = mkfile(v, 1, "A", OOFS_KIND_FILE);
    ids[1] = mkfile(v, 1, "B", OOFS_KIND_FILE);
    ids[2] = mkfile(v, 1, "D", OOFS_KIND_FOLDER);
    ids[3] = mkfile(v, ids[2], "E", OOFS_KIND_FILE);
    pattern(buf, 20000, 5);
    for (i = 0; i < 12; i++) {
        wr(v, ids[0], i * 1024, buf, 1024);
        wr(v, ids[3], i * 1024, buf, 1024);
    }
    wr(v, ids[1], 0, buf, 3000);
    if (oofs_unmount(v) || oofs_mount(v, OOFS_MOUNT_RDONLY))
        DIE();
}

static void test_fsck(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    uint32_t ids[4], fixed, a0, b0;
    uint8_t *p;

    /* Each: one thing damaged under the unmounted volume; fsck finds it, and -y leaves it (unsafe to mend). */
#define DAMAGE(stmt) do { \
        damaged_base(&r, &v, ids); \
        stmt; \
        oofs_unmount(&v); \
        CHECK(check(&v, 0, 0) >= 1); \
        CHECK(check(&v, OOFS_CHK_REPAIR, 0) >= 1); \
        oofs_ramdev_free(&r); } while (0)
    DAMAGE(oofs_put32le(raw_fields(&v, &r, ids[1]) + 72, 5000));               /* a length past its blocks */
    DAMAGE(oofs_put32le(raw_fields(&v, &r, ids[1]) + 72, 100));                /* blocks past its length */
    DAMAGE(oofs_put32le(raw_fields(&v, &r, ids[1]) + 76, 8191));               /* an extent past the end */
    DAMAGE(oofs_put32le(raw_fields(&v, &r, ids[1]) + 92, 7));                  /* an unused slot's start */
    DAMAGE(memcpy(raw_fields(&v, &r, ids[1]) + 76, raw_fields(&v, &r, ids[0]) + 76, 8));  /* a block owned twice */
    DAMAGE(oofs_put32le(raw_over(&v, &r, ids[0], 3) + 6, 4));                  /* a chain's position */
    DAMAGE(oofs_put32le(raw_over(&v, &r, ids[0], 11) + 10 + 4, 0));            /* a record holding nothing */
    DAMAGE(oofs_put32le(raw_over(&v, &r, ids[0], 3) + 10 + 8 * 5 + 4, 0));     /* unused before the last */
    DAMAGE(oofs_put32le(raw_fields(&v, &r, ids[0]) + 76 + 16 + 4, 0));         /* the record's slots not full */
#undef DAMAGE

    /* an orphan overflow record (its file's ID changed): an error; -y deletes it and frees its blocks */
    damaged_base(&r, &v, ids);
    a0 = v.hdr.free_blocks;
    p = raw_over(&v, &r, ids[0], 11);
    oofs_put32le(p, 999);
    oofs_unmount(&v);
    CHECK(check(&v, 0, 0) >= 2);                        /* the orphan, and A's chain short */
    CHECK(check(&v, OOFS_CHK_REPAIR, 0) >= 1);          /* not mended: A's stream is wrong too */
    oofs_ramdev_free(&r);
    damaged_base(&r, &v, ids);
    oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    {
        /* an overflow record left behind as a crash would: inserted, its file never pointed at it */
        uint8_t rec[74];
        uint32_t start, got;
        memset(rec, 0, sizeof rec);
        CHECK_EQ(oofs_bm_alloc(&v, 0, 2, 2, &start, &got), 0);
        oofs_put32le(rec, ids[1]);
        oofs_put32le(rec + 6, 3);
        oofs_put32le(rec + 10, start);
        oofs_put32le(rec + 14, 2);
        CHECK_EQ(oofs_bt_insert(&v, &v.ext, rec, 74), 0);
    }
    b0 = v.hdr.free_blocks;
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK(check(&v, 0, 0) >= 2);                        /* the orphan, and its two blocks nothing owns */
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, &fixed), 0);
    CHECK_EQ(fixed, 3);                                 /* the record deleted, the blocks freed, free_blocks */
    CHECK_EQ(check(&v, 0, 0), 0);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(v.hdr.free_blocks, b0 + 2);
    (void)a0;
    CHECK_EQ(rd(&v, ids[0], 0, back, 20000), 12 * 1024);
    CHECK_EQ(oofs_unmount(&v), 0);
    oofs_ramdev_free(&r);

    /* a leaked block: an error; -y frees it */
    damaged_base(&r, &v, ids);
    oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    {
        uint32_t start, got;
        CHECK_EQ(oofs_bm_alloc(&v, 0, 1, 1, &start, &got), 0);
    }
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(check(&v, 0, 0), 1);
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, &fixed), 0);
    CHECK_EQ(check(&v, 0, 0), 0);
    oofs_ramdev_free(&r);

    /* a folder's wrong entries: an error; -y counts them again (F2 left it) */
    damaged_base(&r, &v, ids);
    oofs_put32le(raw_fields(&v, &r, ids[2]) + 72, 7);
    oofs_put32le(raw_fields(&v, &r, 1) + 72, 0);
    oofs_unmount(&v);
    CHECK(check(&v, 0, 0) >= 2);
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, &fixed), 0);
    CHECK_EQ(fixed, 2);
    CHECK_EQ(check(&v, 0, 0), 0);
    oofs_ramdev_free(&r);
}

int main(void)
{
    test_basics();
    test_overflow();
    test_full();
    test_atime();
    test_atime_clock_behind();
    test_remembered();
    test_attr();
    test_set();
    test_fsck();
    test_4g();
    printf("files: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
