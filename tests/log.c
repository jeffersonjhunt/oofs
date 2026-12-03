/* log.c: F6's unit tests: the intent log (spec/format.md, "The intent log"). Transactions committed and not yet
 * written home, as a crash leaves them: a read-only mount sees them and writes nothing, fsck.oofs checks the volume
 * through them and -y writes them home, a read-write mount replays them. A group (oofs_begin, oofs_end) kept
 * whole or undone whole; one larger than the log refused, changing nothing. A log that names a sector it can't:
 * refused by the mount, emptied by -y. The crash harness (crash.c) cuts the writes; this checks the paths. */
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

static void make(struct oofs_ramdev *r, struct oofs *v)
{
    struct oofs_mkfs_opts o;

    if (oofs_ramdev_init(r, SECTORS))
        DIE();
    oofs_init(v, &r->dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = SECTORS;
    o.block_shift = 9;
    o.node_shift = 11;
    o.log_nodes = 16;
    o.name = T("Log");
    o.name_length = 3;
    if (oofs_mkfs(v, &o) || oofs_mount(v, 0))
        DIE();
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

int main(void)
{
    test_replay();
    test_groups();
    test_bad_log();
    printf("log: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
