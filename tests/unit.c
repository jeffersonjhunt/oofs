/* unit.c: liboofs's unit tests: the accessors, CRC-32 and CRC-32C, dates, names, the volume header and its copy,
 * the bitmap, mkfs, mount and the check, on the RAM block device. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oofs.h"
#include "oofs_host.h"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); checks++; if (a_ != b_) { \
    failures++; fprintf(stderr, "%s:%d: %s is %lld, not %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

static uint8_t node[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock fixed_clock = { 1, { 2026, 12, 3, 14, 30, 58 } };

/* ---- the accessors ---- */
static void test_accessors(void)
{
    uint8_t b[8];

    memset(b, 0xEE, sizeof b);
    oofs_put16le(b + 1, 0x1234);
    CHECK(b[0] == 0xEE && b[1] == 0x34 && b[2] == 0x12 && b[3] == 0xEE);
    CHECK_EQ(oofs_get16le(b + 1), 0x1234);
    oofs_put32le(b + 3, 0xA1B2C3D4UL);
    CHECK(b[3] == 0xD4 && b[4] == 0xC3 && b[5] == 0xB2 && b[6] == 0xA1 && b[7] == 0xEE);
    CHECK_EQ(oofs_get32le(b + 3), 0xA1B2C3D4UL);
    oofs_put32le(b, 0xFFFFFFFFUL);
    CHECK_EQ(oofs_get32le(b), 0xFFFFFFFFUL);
    CHECK_EQ(oofs_get16le(b), 0xFFFF);
}

/* ---- CRC-32 ---- */
static void test_crc(void)
{
    const uint8_t *s = (const uint8_t *)"123456789";

    CHECK_EQ(oofs_crc32(0, s, 9), 0xCBF43926UL);          /* the check value of zlib's crc32 */
    CHECK_EQ(oofs_crc32(0, s, 0), 0);
    CHECK_EQ(oofs_crc32(oofs_crc32(0, s, 4), s + 4, 5), 0xCBF43926UL);
    CHECK_EQ(oofs_crc32c(0, s, 9), 0xE3069283UL);         /* CRC-32C's check value */
    CHECK_EQ(oofs_crc32c(oofs_crc32c(0, s, 4), s + 4, 5), 0xE3069283UL);
}

/* CRC-32C as the library computed it before F6c, a nibble at a time, kept here as the reference for the table. */
static const uint32_t crcc_nibble[16] = {
    0x00000000UL, 0x105EC76FUL, 0x20BD8EDEUL, 0x30E349B1UL, 0x417B1DBCUL, 0x5125DAD3UL, 0x61C69362UL, 0x7198540DUL,
    0x82F63B78UL, 0x92A8FC17UL, 0xA24BB5A6UL, 0xB21572C9UL, 0xC38D26C4UL, 0xD3D3E1ABUL, 0xE330A81AUL, 0xF36E6F75UL
};

static uint32_t crc32c_nibble(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ crcc_nibble[crc & 15];
        crc = (crc >> 4) ^ crcc_nibble[crc & 15];
    }
    return ~crc;
}

static uint32_t xs_state = 0x6C078965UL;

static uint32_t xs32(void)
{
    xs_state ^= xs_state << 13;
    xs_state ^= xs_state >> 17;
    xs_state ^= xs_state << 5;
    return xs_state;
}

/* The table (F6c) is the same function as the nibbles: each of its 256 entries against eight shifts of the
 * polynomial, then random buffers of every length 0-4096 from random seeds, whole and in two pieces. */
static void test_crc32c_table(void)
{
    static uint8_t buf[4096];
    uint32_t i, k, len, seed, cut, want, wrong = 0, entries = 0;
    uint8_t b;

    for (i = 0; i < 256; i++) {
        k = i;
        for (len = 0; len < 8; len++)
            k = (k & 1) ? (k >> 1) ^ 0x82F63B78UL : k >> 1;
        b = (uint8_t)i;
        entries += oofs_crc32c(0xFFFFFFFFUL, &b, 1) != ~k;      /* a start of all ones reads entry b alone */
    }
    CHECK_EQ(entries, 0);
    for (len = 0; len <= sizeof buf; len++) {
        for (i = 0; i < len; i++)
            buf[i] = (uint8_t)xs32();
        seed = len % 4 == 0 ? 0 : xs32();
        cut = len ? xs32() % (len + 1) : 0;
        want = crc32c_nibble(seed, buf, len);
        wrong += oofs_crc32c(seed, buf, len) != want;
        wrong += oofs_crc32c(oofs_crc32c(seed, buf, cut), buf + cut, len - cut) != want;
    }
    CHECK_EQ(wrong, 0);
    CHECK_EQ(crc32c_nibble(0, (const uint8_t *)"123456789", 9), 0xE3069283UL);
}

/* ---- dates ---- */
static uint32_t pack(int y, int mo, int d, int h, int mi, int s, int *err)
{
    struct oofs_tm tm;
    uint32_t date = 0;

    tm.year = (uint16_t)y; tm.month = (uint8_t)mo; tm.day = (uint8_t)d;
    tm.hour = (uint8_t)h; tm.minute = (uint8_t)mi; tm.second = (uint8_t)s;
    *err = oofs_date_pack(&tm, &date);
    return date;
}

static void test_dates(void)
{
    struct oofs_tm tm;
    uint32_t a, b;
    int err;

    a = pack(2026, 12, 3, 14, 30, 59, &err);
    CHECK_EQ(err, 0);
    CHECK_EQ(a, (46UL << 25) | (12UL << 21) | (3UL << 16) | (14UL << 11) | (30UL << 5) | 29);
    CHECK_EQ(oofs_date_unpack(a, &tm), 0);
    CHECK(tm.year == 2026 && tm.month == 12 && tm.day == 3 && tm.hour == 14 && tm.minute == 30 && tm.second == 58);
    pack(1980, 1, 1, 0, 0, 0, &err);
    CHECK_EQ(err, 0);
    pack(2107, 12, 31, 23, 59, 59, &err);
    CHECK_EQ(err, 0);
    pack(1979, 12, 31, 0, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2108, 1, 1, 0, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2026, 0, 1, 0, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2026, 13, 1, 0, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2026, 4, 31, 0, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2024, 2, 29, 0, 0, 0, &err);
    CHECK_EQ(err, 0);
    pack(2023, 2, 29, 0, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2100, 2, 29, 0, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2000, 2, 29, 0, 0, 0, &err);
    CHECK_EQ(err, 0);
    pack(2026, 1, 1, 24, 0, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2026, 1, 1, 0, 60, 0, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    pack(2026, 1, 1, 0, 0, 60, &err);
    CHECK_EQ(err, OOFS_ERANGE);
    CHECK(!oofs_date_valid(0));                             /* 0 is no date */
    CHECK_EQ(oofs_date_unpack(a | 30, &tm), OOFS_ERANGE);   /* second 60 */
    /* as u32s, dates order in time */
    a = pack(2026, 12, 31, 23, 59, 58, &err);
    b = pack(2027, 1, 1, 0, 0, 0, &err);
    CHECK(a < b);
    a = pack(2026, 6, 1, 10, 0, 0, &err);
    b = pack(2026, 6, 1, 10, 0, 2, &err);
    CHECK(a < b);
}

/* ---- names ---- */
static int name(const char *s, uint16_t max)
{
    return oofs_name_check((const uint8_t *)s, (uint16_t)strlen(s), max);
}

static void test_names(void)
{
    uint8_t buf[80];
    uint8_t c;

    CHECK_EQ(name("Work", 63), 0);
    CHECK_EQ(name("\xC9" "cole", 63), 0);                  /* École in Latin-1 */
    CHECK_EQ(name("...", 63), 0);
    CHECK_EQ(name(".a", 63), 0);
    CHECK_EQ(name("a b", 63), 0);
    CHECK_EQ(name("", 63), OOFS_ENAME);
    CHECK_EQ(name(".", 63), OOFS_ENAME);
    CHECK_EQ(name("..", 63), OOFS_ENAME);
    CHECK_EQ(name("a/b", 63), OOFS_ENAME);
    CHECK_EQ(name("a:b", 63), OOFS_ENAME);
    CHECK_EQ(name("a\xA0" "b", 63), OOFS_ENAME);           /* no-break space */
    CHECK_EQ(name("a\xAD" "b", 63), OOFS_ENAME);           /* soft hyphen */
    CHECK_EQ(name("a\x7F", 63), OOFS_ENAME);
    CHECK_EQ(name("a\x9F", 63), OOFS_ENAME);
    CHECK_EQ(name("\x1F", 63), OOFS_ENAME);
    CHECK_EQ(oofs_name_check((const uint8_t *)"a\0b", 3, 63), OOFS_ENAME);
    /* exactly 69 codes are excluded */
    {
        int n = 0;
        for (c = 0;; c++) {
            buf[0] = c;
            if (oofs_name_check(buf, 1, 63) && c != '.')
                n++;
            if (c == 255)
                break;
        }
        CHECK_EQ(n, 69);
    }
    /* lengths: characters, and bytes as UTF-8 */
    memset(buf, 'x', sizeof buf);
    CHECK_EQ(oofs_name_check(buf, 63, 63), 0);
    CHECK_EQ(oofs_name_check(buf, 64, 63), OOFS_ENAME);
    memset(buf, 0xE9, sizeof buf);                          /* é: two bytes in UTF-8 */
    CHECK_EQ(oofs_name_check(buf, 31, 63), 0);
    CHECK_EQ(oofs_name_check(buf, 32, 63), OOFS_ENAME);
    CHECK_EQ(oofs_name_check(buf, 32, 255), 0);
}

/* ---- the header ---- */
static void layout(struct oofs_hdr *h, uint32_t total, uint8_t bs, uint8_t ns, uint16_t lognodes)
{
    struct oofs_mkfs_opts o;
    int err;

    memset(&o, 0, sizeof o);
    o.total_blocks = total;
    o.block_shift = bs;
    o.node_shift = ns;
    o.log_nodes = lognodes;
    o.name = (const uint8_t *)"Test";
    o.name_length = 4;
    err = oofs_mkfs_layout(&o, 0x5D830000UL, h);
    CHECK_EQ(err, 0);
}

/* Encode h and decode it again: the decode's result, then the check's. */
static int round_trip(const struct oofs_hdr *h, struct oofs_hdr *out)
{
    uint8_t buf[OOFS_HDR_SIZE];
    int err;

    oofs_hdr_encode(h, buf);
    err = oofs_hdr_decode(buf, out);
    if (err)
        return err;
    return oofs_hdr_check(out, 0, 0);
}

static void test_header(void)
{
    struct oofs_hdr h, g, x;
    uint8_t a[OOFS_HDR_SIZE], b[OOFS_HDR_SIZE];
    const char *why;

    layout(&h, 1024, 10, 12, 16);
    memcpy(h.writer, "TEST", 4);
    h.next_id = 1000; h.change = 77; h.file_count = 5; h.folder_count = 6; h.checked = 0x5D830001UL;
    CHECK_EQ(round_trip(&h, &g), 0);
    oofs_hdr_encode(&h, a);
    oofs_hdr_encode(&g, b);
    CHECK(memcmp(a, b, sizeof a) == 0);
    CHECK(memcmp(a, "OOFS", 4) == 0);
    CHECK_EQ(oofs_get32le(a + 0x1FC), oofs_crc32(0, a, 0x1FC));
    CHECK_EQ(g.next_id, 1000);
    CHECK_EQ(g.folder_count, 6);
    CHECK(memcmp(g.writer, "TEST", 4) == 0);

    /* the decode's refusals */
    oofs_hdr_encode(&h, a);
    a[0] = 'X';
    CHECK_EQ(oofs_hdr_decode(a, &g), OOFS_ENOTOOFS);
    oofs_hdr_encode(&h, a);
    a[0x100] ^= 1;
    CHECK_EQ(oofs_hdr_decode(a, &g), OOFS_ECORRUPT);
    oofs_hdr_encode(&h, a);
    a[0x1FC] ^= 1;
    CHECK_EQ(oofs_hdr_decode(a, &g), OOFS_ECORRUPT);
    x = h; x.version = 2;                                   /* a later version: refused by its number */
    oofs_hdr_encode(&x, a);
    CHECK_EQ(oofs_hdr_decode(a, &g), OOFS_EVERSION);
    CHECK_EQ(g.version, 2);
    x = h; x.version = 0;                                   /* version 0, the draft: refused too */
    oofs_hdr_encode(&x, a);
    CHECK_EQ(oofs_hdr_decode(a, &g), OOFS_EVERSION);
    CHECK_EQ(g.version, 0);
    oofs_hdr_encode(&h, a);
    a[0x150] = 1;                                           /* a reserved byte, with a good CRC */
    oofs_put32le(a + 0x1FC, oofs_crc32(0, a, 0x1FC));
    CHECK_EQ(oofs_hdr_decode(a, &g), 0);
    CHECK_EQ(oofs_hdr_check(&g, 0, &why), OOFS_ECORRUPT);

    /* each field's validation: a good CRC, a bad value */
#define BAD(stmt) do { x = h; stmt; CHECK_EQ(round_trip(&x, &g), OOFS_ECORRUPT); } while (0)
#define GOOD(stmt) do { x = h; stmt; CHECK_EQ(round_trip(&x, &g), 0); } while (0)
    BAD(x.block_shift = 8);
    BAD(x.block_shift = 17);
    BAD(x.node_shift = 10);
    BAD(x.node_shift = 14);
    BAD(x.name_encoding = 1);
    BAD(x.copy = 2);
    GOOD(x.copy = 1);
    BAD(x.volume_flags = 0x0008);
    GOOD(x.volume_flags = OOFS_VF_CLEAN | OOFS_VF_LOCKED | OOFS_VF_DAMAGED);
    BAD(x.total_blocks = 2);
    BAD(x.total_blocks = 40);                               /* the catalog passes the end */
    BAD(x.free_blocks = 1025);
    GOOD(x.free_blocks = 1024);
    BAD(x.next_id = 15);
    GOOD(x.next_id = 16);
    BAD(x.reserved34 = 1);
    BAD(x.bitmap_blocks = 2);
    BAD(x.bitmap_blocks = 0);
    BAD(x.log_blocks = 63);                                 /* under 16 nodes of 4 KiB */
    BAD(x.log_blocks = 0);                                  /* log_start without a log */
    GOOD(x.log_blocks = 0; x.log_start = 0);
    BAD(x.log_start = 1);                                   /* over the header's block */
    BAD(x.bitmap_start = 0);
    BAD(x.extents_length += 1024);
    BAD(x.extents_length = 0);
    BAD(x.extents_length = 2048);                           /* not a multiple of N */
    BAD(x.catalog_extents[0].start = x.extents_extents[0].start);   /* overlap */
    BAD(x.catalog_extents[0].start = 1023);                 /* the last block */
    BAD(x.catalog_extents[0].start = 1020);                 /* past the end */
    BAD(x.catalog_extents[1].start = 5);                    /* an unused slot with a start */
    BAD(x.catalog_extents[1].count = 8; x.catalog_extents[1].start = 900;
        x.catalog_extents[2].count = 0);                    /* covers more than the length */
    BAD(x.catalog_extents[2].start = 900; x.catalog_extents[2].count = 8; x.catalog_length += 8192); /* a gap */
    BAD(x.name_length = 0);
    BAD(x.name_length = 64);
    BAD(x.name[1] = ':');
    BAD(x.name[10] = 'x');                                  /* past name_length */
    GOOD(x.name_length = 63; memset(x.name, 'n', 63));
#undef BAD
#undef GOOD
    /* the device's size bounds the volume */
    CHECK_EQ(oofs_hdr_check(&h, 2048, 0), 0);
    CHECK_EQ(oofs_hdr_check(&h, 2047, 0), OOFS_ECORRUPT);

    /* the head's blocks and the alternate's place */
    CHECK_EQ(oofs_head_blocks(9), 3);
    CHECK_EQ(oofs_head_blocks(10), 2);
    CHECK_EQ(oofs_head_blocks(11), 1);
    CHECK_EQ(oofs_head_blocks(16), 1);
    CHECK_EQ(oofs_alt_sector(1024, 10), 2047);
    CHECK_EQ(oofs_alt_sector(100, 9), 99);
}

/* ---- on the RAM device ---- */
static int make(struct oofs_ramdev *r, struct oofs *v, uint32_t sectors, uint8_t bs, uint8_t ns, int lognodes)
{
    struct oofs_mkfs_opts o;

    if (oofs_ramdev_init(r, sectors))
        abort();
    oofs_init(v, &r->dev, oofs_hostclock, &fixed_clock, node, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = sectors >> (bs - 9);
    o.block_shift = bs;
    o.node_shift = ns;
    o.log_nodes = lognodes < 0 ? oofs_mkfs_default_log(o.total_blocks, bs, ns) : (uint16_t)lognodes;
    o.name = (const uint8_t *)"Unit";
    o.name_length = 4;
    return oofs_mkfs(v, &o);
}

static void test_mount(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_hdr h;
    struct oofs_check_result res;
    uint32_t n, lba;
    uint32_t date;

    CHECK_EQ(make(&r, &v, 4096, 10, 12, -1), 0);
    oofs_date_pack(&fixed_clock.tm, &date);
    CHECK_EQ(oofs_hdr_read(&v, OOFS_HDR_SECTOR, &h), 0);
    CHECK_EQ(h.created, date);
    CHECK(h.volume_flags == OOFS_VF_CLEAN);
    CHECK_EQ(oofs_check(&v, 0, 0, 0, &res), 0);
    CHECK_EQ(res.errors, 0);

    /* read-write: CLEAN clear on disk while mounted, set again at unmount, the alternate too */
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(oofs_mount(&v, 0), OOFS_EBUSY);
    CHECK_EQ(oofs_hdr_read(&v, OOFS_HDR_SECTOR, &h), 0);
    CHECK(!(h.volume_flags & OOFS_VF_CLEAN));
    CHECK(memcmp(h.writer, "OOFL", 4) == 0);
    CHECK_EQ(oofs_check(&v, 0, 0, 0, &res), OOFS_EBUSY);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_hdr_read(&v, OOFS_HDR_SECTOR, &h), 0);
    CHECK(h.volume_flags & OOFS_VF_CLEAN);
    CHECK_EQ(oofs_hdr_read(&v, 4095, &h), 0);
    CHECK(h.copy == 1 && (h.volume_flags & OOFS_VF_CLEAN));
    CHECK_EQ(oofs_unmount(&v), OOFS_EBUSY);

    /* an unclean volume mounts, and its free count is recounted */
    CHECK_EQ(oofs_mount(&v, 0), 0);
    n = v.hdr.free_blocks;
    v.hdr.free_blocks = 7;
    CHECK_EQ(oofs_hdr_write(&v, &v.hdr, 0), 0);             /* as a crash would leave it */
    v.mounted = 0;
    CHECK_EQ(oofs_check(&v, 0, 0, 0, &res), 0);
    CHECK_EQ(res.errors, 2);                                /* CLEAN clear; the free count */
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK(v.was_unclean);
    CHECK_EQ(v.hdr.free_blocks, n);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_check(&v, 0, 0, 0, &res), 0);
    CHECK_EQ(res.errors, 0);

    /* LOCKED mounts read-only only; DAMAGED waits for fsck */
    CHECK_EQ(oofs_hdr_read(&v, OOFS_HDR_SECTOR, &h), 0);
    h.volume_flags |= OOFS_VF_LOCKED;
    CHECK_EQ(oofs_hdr_write(&v, &h, 0), 0);
    CHECK_EQ(oofs_mount(&v, 0), OOFS_EROFS);
    v.mounted = 0;
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 1, 1, &n, &lba), OOFS_EROFS);
    CHECK_EQ(oofs_unmount(&v), 0);
    h.volume_flags = OOFS_VF_CLEAN | OOFS_VF_DAMAGED;
    CHECK_EQ(oofs_hdr_write(&v, &h, 0), 0);
    CHECK_EQ(oofs_mount(&v, 0), OOFS_EDAMAGED);
    v.mounted = 0;
    h.volume_flags = OOFS_VF_CLEAN;
    CHECK_EQ(oofs_hdr_write(&v, &h, 0), 0);

    /* a damaged primary: mount refuses it; the alternate is found and the check reads through it */
    r.data[OOFS_HDR_SECTOR * 512 + 0x20] ^= 0x40;
    CHECK_EQ(oofs_mount(&v, 0), OOFS_ECORRUPT);
    CHECK_EQ(oofs_hdr_find_alt(&v, &h, &lba), 0);
    CHECK_EQ(lba, 4095);
    CHECK_EQ(h.copy, 1);
    CHECK_EQ(h.total_blocks, 2048);
    CHECK_EQ(oofs_check(&v, 0, 0, 0, &res), 0);
    CHECK(res.used_alternate);
    CHECK_EQ(res.errors, 1);                                /* the primary */
    /* repaired: the primary restored from the alternate, once the catalog is read (point 23) */
    CHECK_EQ(oofs_check(&v, OOFS_CHK_REPAIR, 0, 0, &res), 0);
    CHECK(!res.used_alternate);
    CHECK_EQ(res.errors, 0);
    CHECK_EQ(res.fixed, 1);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    CHECK_EQ(oofs_unmount(&v), 0);
    /* both damaged: no volume */
    r.data[OOFS_HDR_SECTOR * 512 + 0x20] ^= 0x40;
    r.data[4095 * 512 + 0x20] ^= 0x40;
    CHECK_EQ(oofs_hdr_find_alt(&v, &h, &lba), OOFS_ECORRUPT);
    oofs_ramdev_free(&r);

    /* the alternate found when the device's end isn't a 64 KiB multiple: 1000 blocks of 512 */
    CHECK_EQ(make(&r, &v, 1000, 9, 11, 0), 0);
    r.data[OOFS_HDR_SECTOR * 512] = 0;
    CHECK_EQ(oofs_hdr_find_alt(&v, &h, &lba), 0);
    CHECK_EQ(lba, 999);
    oofs_ramdev_free(&r);

    /* a write that fails stops mkfs with the device's error */
    if (oofs_ramdev_init(&r, 4096))
        abort();
    r.fail_after = 5;
    {
        struct oofs_mkfs_opts o;
        memset(&o, 0, sizeof o);
        o.total_blocks = 2048; o.block_shift = 10; o.node_shift = 12; o.log_nodes = 16;
        o.name = (const uint8_t *)"X"; o.name_length = 1;
        oofs_init(&v, &r.dev, 0, 0, node, OOFS_NODE_MAX);
        CHECK_EQ(oofs_mkfs(&v, &o), OOFS_EIO);
        o.log_nodes = 1;
        CHECK_EQ(oofs_mkfs(&v, &o), OOFS_EINVAL);
        o.log_nodes = 0; o.total_blocks = 4096;
        CHECK_EQ(oofs_mkfs(&v, &o), OOFS_ENOSPC);           /* larger than the device */
        o.total_blocks = 8;
        CHECK_EQ(oofs_mkfs(&v, &o), OOFS_ENOSPC);           /* too small for its structures */
    }
    oofs_ramdev_free(&r);
}

static void test_bitmap(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_check_result res;
    uint32_t total, freeb, first, s, g, n, s2;
    uint8_t used;

    /* 512-byte blocks, 20,000 of them: a bitmap of 5 sectors, so runs cross sector boundaries */
    CHECK_EQ(make(&r, &v, 20000, 9, 11, 0), 0);
    CHECK_EQ(oofs_bm_get(&v, 0, &used), OOFS_EBUSY);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    total = v.hdr.total_blocks;
    freeb = v.hdr.free_blocks;
    first = total - 1 - freeb;                              /* mkfs's areas are all before the free run */
    CHECK_EQ(oofs_bm_count_free(&v, &n), 0);
    CHECK_EQ(n, freeb);
    CHECK_EQ(oofs_bm_get(&v, 0, &used), 0);
    CHECK(used);
    CHECK_EQ(oofs_bm_get(&v, first - 1, &used), 0);
    CHECK(used);
    CHECK_EQ(oofs_bm_get(&v, first, &used), 0);
    CHECK(!used);
    CHECK_EQ(oofs_bm_get(&v, total - 2, &used), 0);
    CHECK(!used);
    CHECK_EQ(oofs_bm_get(&v, total - 1, &used), 0);
    CHECK(used);                                            /* the alternate's */
    CHECK_EQ(oofs_bm_get(&v, total, &used), OOFS_EINVAL);

    /* allocate, at most max */
    CHECK_EQ(oofs_bm_alloc(&v, 0, 1, 10, &s, &g), 0);
    CHECK_EQ(s, first);
    CHECK_EQ(g, 10);
    CHECK_EQ(v.hdr.free_blocks, freeb - 10);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 3, 3, &s, &g), 0);
    CHECK_EQ(s, first + 10);
    CHECK_EQ(g, 3);
    /* free the first run; a run of 12 doesn't fit in its hole of 10 and is placed after */
    CHECK_EQ(oofs_bm_free(&v, first, 10), 0);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 12, 12, &s, &g), 0);
    CHECK_EQ(s, first + 13);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 5, 100, &s, &g), 0);     /* the hole, taken whole */
    CHECK_EQ(s, first);
    CHECK_EQ(g, 10);
    /* freeing what is free, marking what is used: refused, nothing changed */
    n = v.hdr.free_blocks;
    CHECK_EQ(oofs_bm_free(&v, first + 24, 2), OOFS_ECORRUPT);
    CHECK_EQ(oofs_bm_mark(&v, first + 20, 10), OOFS_ECORRUPT);
    CHECK_EQ(oofs_bm_get(&v, first + 26, &used), 0);
    CHECK(!used);
    CHECK_EQ(v.hdr.free_blocks, n);
    CHECK_EQ(oofs_bm_free(&v, total - 1, 1), 0);            /* allowed by the bitmap, put back */
    CHECK_EQ(oofs_bm_mark(&v, total - 1, 1), 0);
    CHECK_EQ(oofs_bm_free(&v, total - 1, 2), OOFS_EINVAL);
    CHECK_EQ(oofs_bm_free(&v, 5, 0), OOFS_EINVAL);
    /* a run across a sector of the bitmap (4,096 blocks) */
    CHECK_EQ(oofs_bm_mark(&v, 4090, 20), 0);
    CHECK_EQ(oofs_bm_get(&v, 4096, &used), 0);
    CHECK(used);
    CHECK_EQ(oofs_bm_free(&v, 4093, 7), 0);
    CHECK_EQ(oofs_bm_alloc(&v, 4000, 7, 7, &s, &g), 0);     /* the hint, then first fit */
    CHECK_EQ(s, 4000);
    CHECK_EQ(oofs_bm_alloc(&v, 4088, 7, 7, &s, &g), 0);
    CHECK_EQ(s, 4093);
    /* the hint wraps */
    CHECK_EQ(oofs_bm_alloc(&v, total - 1, 1, 1, &s, &g), 0);
    CHECK_EQ(s, first + 25);
    /* allocate everything: the last free block is total - 2 */
    n = v.hdr.free_blocks;
    s2 = 0;
    while (oofs_bm_alloc(&v, 0, 1, 1000, &s, &g) == 0)
        s2 = s + g;
    CHECK_EQ(s2, total - 1);
    CHECK_EQ(v.hdr.free_blocks, 0);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 1, 1, &s, &g), OOFS_ENOSPC);
    CHECK_EQ(oofs_bm_count_free(&v, &n), 0);
    CHECK_EQ(n, 0);
    CHECK_EQ(oofs_bm_free(&v, total - 2, 1), 0);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 2, 2, &s, &g), OOFS_ENOSPC);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 1, 2, &s, &g), 0);
    CHECK_EQ(s, total - 2);
    CHECK_EQ(g, 1);
    CHECK_EQ(oofs_bm_alloc(&v, 0, 0, 2, &s, &g), OOFS_EINVAL);
    CHECK_EQ(oofs_unmount(&v), 0);
    /* the counts reach the disk; the check now finds blocks nothing holds (F1's check knows no files) */
    CHECK_EQ(oofs_check(&v, 0, 0, 0, &res), 0);
    CHECK(res.errors > 0);
    oofs_ramdev_free(&r);

    /* block counts that end mid-byte, at each block size */
    for (n = 9; n <= 16; n++) {
        uint32_t sectors = ((uint32_t)(n == 9 ? 3001 : 307) << (n - 9));
        CHECK_EQ(make(&r, &v, sectors, (uint8_t)n, 11, 0), 0);
        CHECK_EQ(oofs_mount(&v, 0), 0);
        CHECK_EQ(oofs_bm_count_free(&v, &g), 0);
        CHECK_EQ(g, v.hdr.free_blocks);
        CHECK_EQ(oofs_bm_alloc(&v, 0, 1, 0xFFFFFFFFUL, &s, &g), 0);
        CHECK_EQ(s + g, v.hdr.total_blocks - 1);
        CHECK_EQ(oofs_bm_free(&v, s, g), 0);
        CHECK_EQ(oofs_unmount(&v), 0);
        CHECK_EQ(oofs_check(&v, 0, 0, 0, &res), 0);
        CHECK_EQ(res.errors, 0);
        oofs_ramdev_free(&r);
    }
}

int main(void)
{
    test_accessors();
    test_crc();
    test_crc32c_table();
    test_dates();
    test_names();
    test_header();
    test_mount();
    test_bitmap();
    printf("unit: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
