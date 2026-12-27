/* log.c: F6's unit tests: the intent log (spec/format.md, "The intent log"). Transactions committed and not yet
 * written home, as a crash leaves them: a read-only mount sees them and writes nothing, fsck.oofs checks the volume
 * through them and -y writes them home, a read-write mount replays them. A group (oofs_begin, oofs_end) kept
 * whole or undone whole; one larger than the log refused, changing nothing. A log that names a sector it can't:
 * refused by the mount, emptied by -y. The index of the log's homes (point 53) against a search of every home, F6's
 * way. The crash harness (crash.c) cuts the writes; this checks the paths. */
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

#define SECTORS 8192u
#define T(s) ((const uint8_t *)(s))

static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 18, 0, 0 } };
static uint8_t crashed[SECTORS * 512u], copy[SECTORS * 512u];
static unsigned long notes, infos;

static void report(void *user, int level, const char *fmt, uint32_t a, uint32_t b)
{
    (void)user;
    (void)a;
    (void)b;
    if (level == OOFS_CHK_INFO && strstr(fmt, "intent log"))
        infos++;
    if (level == OOFS_CHK_FIXED && strstr(fmt, "intent log"))
        notes++;
}

static void make_log(struct oofs_ramdev *r, struct oofs *v, uint16_t log_nodes)
{
    struct oofs_mkfs_opts o;

    if (oofs_ramdev_init(r, SECTORS))
        DIE();
    oofs_init(v, &r->dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = SECTORS;
    o.block_shift = 9;
    o.node_shift = 11;
    o.log_nodes = log_nodes;
    o.name = T("Log");
    o.name_length = 3;
    if (oofs_mkfs(v, &o) || oofs_mount(v, 0))
        DIE();
}

static void make(struct oofs_ramdev *r, struct oofs *v)
{
    make_log(r, v, 16);
}

static int exists(struct oofs *v, const char *name)
{
    struct oofs_entry e;

    return oofs_lookup(v, OOFS_ID_ROOT, T(name), (uint16_t)strlen(name), &e) == 0;
}

static uint32_t fsck(struct oofs *v, uint8_t flags, uint32_t *fixed)
{
    struct oofs_check_result res;
    int err = oofs_check(v, flags, report, 0, &res);

    if (fixed)
        *fixed = res.fixed;
    return err ? 9998 : res.errors;
}

/* The disk as a crash now would leave it (every write made so far landed): into crashed. */
static void crash(struct oofs_ramdev *r)
{
    memcpy(crashed, r->data, sizeof crashed);
}

static void restore(struct oofs_ramdev *r, struct oofs *v)
{
    memcpy(r->data, crashed, sizeof crashed);
    oofs_init(v, &r->dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
}

static void test_replay(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    uint32_t fixed;
    char name[16];
    int i;

    make(&r, &v);
    for (i = 0; i < 6; i++) {
        snprintf(name, sizeof name, "f%d", i);
        CHECK_EQ(oofs_create(&v, OOFS_ID_ROOT, T(name), (uint16_t)strlen(name), OOFS_KIND_FILE, &e), 0);
    }
    CHECK(v.log_done > 1);                          /* committed, not yet home */
    crash(&r);

    /* read-only: seen through the log, nothing written */
    restore(&r, &v);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    CHECK(v.log_replayed > 0);
    CHECK(exists(&v, "f0") && exists(&v, "f5"));
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK(!memcmp(r.data, crashed, sizeof crashed));

    /* fsck -n: checked as replayed, CLEAN clear the one error, nothing written */
    infos = 0;
    CHECK_EQ(fsck(&v, 0, 0), 1);
    CHECK_EQ(infos, 1);
    CHECK(!memcmp(r.data, crashed, sizeof crashed));

    /* fsck -y writes them home; then clean, and a mount has nothing to replay */
    notes = 0;
    fsck(&v, OOFS_CHK_REPAIR, &fixed);
    CHECK_EQ(notes, 1);
    CHECK_EQ(fsck(&v, 0, 0), 0);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(v.log_replayed, 0);
    CHECK(exists(&v, "f5"));
    CHECK_EQ(oofs_unmount(&v), 0);

    /* a read-write mount replays them */
    restore(&r, &v);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK(v.log_replayed > 0);
    CHECK(v.was_unclean);
    CHECK(exists(&v, "f0") && exists(&v, "f5"));
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(fsck(&v, 0, 0), 0);
    oofs_ramdev_free(&r);
}

static void test_groups(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    char name[40];
    int i, err;

    make(&r, &v);
    /* kept whole */
    CHECK_EQ(oofs_begin(&v), 0);
    CHECK_EQ(oofs_create(&v, OOFS_ID_ROOT, T("a"), 1, OOFS_KIND_FILE, &e), 0);
    CHECK_EQ(oofs_create(&v, OOFS_ID_ROOT, T("b"), 1, OOFS_KIND_FILE, &e), 0);
    CHECK_EQ(oofs_sync(&v), OOFS_EBUSY);           /* not inside a group */
    CHECK_EQ(oofs_end(&v, 0), 0);
    CHECK(exists(&v, "a") && exists(&v, "b"));
    /* undone whole: the second call fails, so the first is undone too */
    CHECK_EQ(oofs_begin(&v), 0);
    CHECK_EQ(oofs_create(&v, OOFS_ID_ROOT, T("c"), 1, OOFS_KIND_FILE, &e), 0);
    err = oofs_create(&v, OOFS_ID_ROOT, T("a"), 1, OOFS_KIND_FILE, &e);
    CHECK_EQ(err, OOFS_EEXIST);
    CHECK_EQ(oofs_end(&v, err), OOFS_EEXIST);
    CHECK(!exists(&v, "c"));
    /* undone by the caller, though every call succeeded */
    CHECK_EQ(oofs_begin(&v), 0);
    CHECK_EQ(oofs_remove(&v, OOFS_ID_ROOT, T("a"), 1), 0);
    CHECK_EQ(oofs_end(&v, OOFS_EINVAL), OOFS_EINVAL);
    CHECK(exists(&v, "a"));

    /* larger than the log: OOFS_EAGAIN with the log emptied for a second try, then OOFS_ENOSPC; nothing kept */
    CHECK_EQ(oofs_begin(&v), 0);
    err = 0;
    for (i = 0; i < 400 && !err; i++) {
        snprintf(name, sizeof name, "a long name for file %03d", i);
        err = oofs_create(&v, OOFS_ID_ROOT, T(name), (uint16_t)strlen(name), OOFS_KIND_FILE, &e);
    }
    CHECK_EQ(err, OOFS_ENOSPC);
    CHECK_EQ(oofs_end(&v, err), OOFS_EAGAIN);
    CHECK_EQ(v.log_done, 1);
    CHECK_EQ(oofs_begin(&v), 0);
    err = 0;
    for (i = 0; i < 400 && !err; i++) {
        snprintf(name, sizeof name, "a long name for file %03d", i);
        err = oofs_create(&v, OOFS_ID_ROOT, T(name), (uint16_t)strlen(name), OOFS_KIND_FILE, &e);
    }
    CHECK_EQ(oofs_end(&v, err), OOFS_ENOSPC);
    CHECK(!exists(&v, "a long name for file 000"));
    CHECK(exists(&v, "a") && exists(&v, "b"));
    /* each create alone fits */
    for (i = 0; i < 400; i++) {
        snprintf(name, sizeof name, "a long name for file %03d", i);
        CHECK_EQ(oofs_create(&v, OOFS_ID_ROOT, T(name), (uint16_t)strlen(name), OOFS_KIND_FILE, &e), 0);
    }
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(fsck(&v, 0, 0), 0);
    oofs_ramdev_free(&r);
}

static void test_bad_log(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    uint8_t *d;
    uint32_t lba, n, crc, i, fixed;
    uint16_t D;

    make(&r, &v);
    CHECK_EQ(oofs_create(&v, OOFS_ID_ROOT, T("x"), 1, OOFS_KIND_FILE, &e), 0);
    lba = v.log_lba;
    D = v.log_desc;
    crash(&r);
    /* the first transaction's first home made a sector of the log itself, its CRC made good again */
    d = crashed + (size_t)(lba + 1) * 512;
    CHECK(!memcmp(d, "OOTX", 4));
    n = oofs_get32le(d + 16);
    oofs_put32le(d + 24, lba + 2);
    crc = oofs_crc32c(0, d, (uint32_t)D * 512 - 4);
    for (i = 0; i < n; i++)
        crc = oofs_crc32c(crc, d + (size_t)(D + i) * 512, 512);
    oofs_put32le(d + (size_t)D * 512 - 4, crc);
    restore(&r, &v);
    CHECK_EQ(oofs_mount(&v, 0), OOFS_ECORRUPT);
    memcpy(copy, r.data, sizeof copy);
    CHECK(fsck(&v, 0, 0) >= 1);
    CHECK(!memcmp(r.data, copy, sizeof copy));
    notes = 0;
    fsck(&v, OOFS_CHK_REPAIR, &fixed);
    CHECK_EQ(notes, 1);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(v.log_replayed, 0);
    CHECK_EQ(oofs_unmount(&v), 0);
    oofs_ramdev_free(&r);
}

/* ---- The index of the log's homes ----
 *
 * Sectors IX_LO to IX_HI - 1 (free blocks, outside the log) are written through the log in random transactions:
 * kept, undone, written outside a transaction, filling the log, emptied by a checkpoint, found again by a mount.
 * After each step, random reads through the library (the index) must give what F6's search of every home gives,
 * and the stamps each sector was last given by a call that was kept. */
#define IX_LO 4096u
#define IX_HI 7680u
#define IX_N  (IX_HI - IX_LO)

static uint32_t ix_kept[IX_N], ix_open[IX_N], ix_stamp;
static uint8_t ix_buf[2][96 * 512u];
static unsigned long ix_rand = 1;

static uint32_t rnd(uint32_t n)
{
    ix_rand = ix_rand * 1103515245UL + 12345UL;
    return (uint32_t)((ix_rand >> 8) & 0xFFFFFFUL) % n;
}

/* F6's overlay: the disk, then every home in log_map in order, so that the last copy wins. */
static void ix_linear(struct oofs_ramdev *r, struct oofs *v, uint32_t lba, uint32_t count, uint8_t *buf)
{
    uint32_t i, t;

    memcpy(buf, r->data + (size_t)lba * 512, (size_t)count * 512);
    for (i = 1; i < v->log_end; i++) {
        t = v->log_map[i];
        if (t && t - lba < count)
            memcpy(buf + (size_t)(t - lba) * 512, r->data + (size_t)(v->log_lba + i) * 512, 512);
    }
}

/* Every home in log_map has its bit (a bit may stay set for a home forgotten or undone). */
static int ix_sound(const struct oofs *v)
{
    uint32_t i, t;

    for (i = 1; i < v->log_end; i++) {
        t = v->log_map[i] & 511;
        if (v->log_map[i] && !(v->log_index[t >> 3] >> (t & 7) & 1))
            return 0;
    }
    return 1;
}

/* The bits set: none once the log is emptied. */
static uint32_t ix_bits(const struct oofs *v)
{
    uint32_t i, n = 0;

    for (i = 0; i < 8 * OOFS_LOG_INDEX; i++)
        n += v->log_index[i >> 3] >> (i & 7) & 1;
    return n;
}

/* Random reads in and around the range, up to 96 sectors (three of the overlay's runs): the library against the
 * linear search, and the range against the stamps (open: the open transaction's). */
static void ix_reads(struct oofs_ramdev *r, struct oofs *v, int open, int n)
{
    uint32_t lba, count, s, bad = 0;
    const uint32_t *want = open ? ix_open : ix_kept;

    CHECK(ix_sound(v));
    while (n--) {
        count = 1 + rnd(rnd(4) ? 8 : 96);
        lba = IX_LO - 16 + rnd(IX_N + 32 - count);
        if (oofs_read_sectors(v, lba, count, ix_buf[0])) {
            bad++;
            continue;
        }
        ix_linear(r, v, lba, count, ix_buf[1]);
        if (memcmp(ix_buf[0], ix_buf[1], (size_t)count * 512))
            bad++;
        for (s = 0; s < count; s++)
            if (lba + s >= IX_LO && lba + s < IX_HI
                && oofs_get32le(ix_buf[0] + (size_t)s * 512 + 100) != want[lba + s - IX_LO])
                bad++;
    }
    CHECK_EQ(bad, 0);
}

/* count sectors from IX_LO + at, each given a new stamp: in the transaction (open) or outside one. */
static int ix_write(struct oofs *v, uint32_t at, uint32_t count, int open)
{
    uint32_t s;
    int err;

    memset(ix_buf[0], 0, (size_t)count * 512);
    for (s = 0; s < count; s++)
        oofs_put32le(ix_buf[0] + (size_t)s * 512 + 100, ++ix_stamp);
    err = oofs_write_sectors(v, IX_LO + at, count, ix_buf[0]);
    for (s = 0; !err && s < count; s++) {
        ix_open[at + s] = oofs_get32le(ix_buf[0] + (size_t)s * 512 + 100);
        if (!open)
            ix_kept[at + s] = ix_open[at + s];
    }
    return err;
}

static void test_index(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    uint32_t round, k, at, count, gen, emptied = 0;
    int keep, err;

    make_log(&r, &v, 128);                          /* 512 sectors: the library's whole log_map */
    CHECK_EQ(v.log_lim, OOFS_LOG_SLOTS);
    if (v.log_lba < IX_HI && v.log_lba + v.log_lim > IX_LO)
        DIE();
    ix_reads(&r, &v, 0, 50);                        /* the empty log */

    for (round = 0; round < 400; round++) {
        gen = v.log_gen;
        CHECK_EQ(oofs_tx_begin(&v), 0);
        emptied += v.log_gen != gen;                /* a checkpoint: the log was half full */
        memcpy(ix_open, ix_kept, sizeof ix_open);
        /* a few runs, often over sectors written before (a hot node), sometimes anywhere in the range */
        for (k = 1 + rnd(6); k; k--) {
            count = 1 + rnd(8);
            at = rnd(4) ? rnd(64) * 8 : rnd(IX_N - count);
            CHECK_EQ(ix_write(&v, at, count, 1), 0);
        }
        ix_reads(&r, &v, 1, 8);
        keep = rnd(8) != 0;
        CHECK_EQ(oofs_tx_end(&v, 0, keep), keep ? 0 : OOFS_ENOSPC);
        if (keep)
            memcpy(ix_kept, ix_open, sizeof ix_kept);
        if (rnd(10) == 0) {
            /* outside a transaction: straight to the disk, the log's copies forgotten */
            count = 1 + rnd(8);
            CHECK_EQ(ix_write(&v, rnd(64) * 8, count, 0), 0);
        }
        ix_reads(&r, &v, 0, 8);
    }
    CHECK(emptied > 0);

    /* a full log: one transaction of distinct sectors to log_map's end, its bits most of the index; then a write
     * that doesn't fit */
    CHECK_EQ(oofs_log_checkpoint(&v), 0);
    CHECK_EQ(ix_bits(&v), 0);
    ix_reads(&r, &v, 0, 20);
    CHECK_EQ(oofs_tx_begin(&v), 0);
    memcpy(ix_open, ix_kept, sizeof ix_open);
    for (at = 0; v.log_end < v.log_lim; at += 7)
        CHECK_EQ(ix_write(&v, at, 1, 1), 0);
    CHECK_EQ(v.log_end, OOFS_LOG_SLOTS);
    CHECK(ix_bits(&v) > 400);
    ix_reads(&r, &v, 1, 200);
    CHECK_EQ(ix_write(&v, IX_N - 1, 1, 1), OOFS_ENOSPC);
    CHECK_EQ(oofs_tx_end(&v, 0, 1), OOFS_ENOSPC);    /* larger than the whole log: undone */
    CHECK_EQ(v.log_done, 1);
    ix_reads(&r, &v, 0, 20);

    /* committed and not home, as a crash leaves them: a mount's scan builds the index again */
    gen = v.log_gen;
    for (round = 0; round < 12; round++) {
        CHECK_EQ(oofs_tx_begin(&v), 0);
        memcpy(ix_open, ix_kept, sizeof ix_open);
        for (k = 0; k < 8; k++) {
            /* one draw at a time: the order of a call's arguments is the compiler's, and differs by machine */
            at = rnd(IX_N - 4);
            count = 1 + rnd(4);
            CHECK_EQ(ix_write(&v, at, count, 1), 0);
        }
        CHECK_EQ(oofs_tx_end(&v, 0, 1), 0);
        memcpy(ix_kept, ix_open, sizeof ix_kept);
    }
    /* no checkpoint in the rounds: one (under half the log left) would leave fewer than twelve to replay */
    CHECK_EQ(v.log_gen, gen);
    CHECK(v.log_done > 1);
    crash(&r);
    restore(&r, &v);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    CHECK_EQ(v.log_replayed, 12);
    ix_reads(&r, &v, 0, 200);
    CHECK_EQ(oofs_unmount(&v), 0);
    err = oofs_mount(&v, 0);                        /* replayed: home, the log and its index empty */
    CHECK_EQ(err, 0);
    CHECK_EQ(v.log_done, 1);
    CHECK_EQ(ix_bits(&v), 0);
    ix_reads(&r, &v, 0, 50);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(fsck(&v, 0, 0), 0);
    oofs_ramdev_free(&r);
}

int main(void)
{
    test_index();
    test_replay();
    test_groups();
    test_bad_log();
    printf("log: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
