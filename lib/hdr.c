/* hdr.c: the volume header and its alternate (spec/format.md, "The volume header"). */
#include <string.h>
#include "oofs.h"

/* Field offsets */
#define H_MAGIC     0x000
#define H_VERSION   0x004
#define H_BSHIFT    0x006
#define H_NSHIFT    0x007
#define H_ENCODING  0x008
#define H_COPY      0x009
#define H_FLAGS     0x00A
#define H_TOTAL     0x00C
#define H_FREE      0x010
#define H_NEXTID    0x014
#define H_CHANGE    0x018
#define H_FILES     0x01C
#define H_FOLDERS   0x020
#define H_CREATED   0x024
#define H_MODIFIED  0x028
#define H_CHECKED   0x02C
#define H_WRITER    0x030
#define H_RES34     0x034
#define H_BMSTART   0x038
#define H_BMBLOCKS  0x03C
#define H_LOGSTART  0x040
#define H_LOGBLOCKS 0x044
#define H_EXTLEN    0x048
#define H_EXTEXT    0x04C
#define H_CATLEN    0x08C
#define H_CATEXT    0x090
#define H_NAMELEN   0x0D0
#define H_NAME      0x0D1
#define H_RES110    0x110
#define H_CRC       0x1FC

static const uint8_t magic[4] = { 'O', 'O', 'F', 'S' };

uint32_t oofs_head_blocks(uint8_t block_shift)
{
    return (uint32_t)((1536UL + (1UL << block_shift) - 1) >> block_shift);
}

uint32_t oofs_alt_sector(uint32_t total_blocks, uint8_t block_shift)
{
    return (total_blocks << (block_shift - OOFS_SECTOR_SHIFT)) - 1;
}

static void get_extents(const uint8_t *p, struct oofs_extent *e)
{
    int i;
    for (i = 0; i < OOFS_HDR_EXTENTS; i++, p += 8) {
        e[i].start = oofs_get32le(p);
        e[i].count = oofs_get32le(p + 4);
    }
}

static void put_extents(uint8_t *p, const struct oofs_extent *e)
{
    int i;
    for (i = 0; i < OOFS_HDR_EXTENTS; i++, p += 8) {
        oofs_put32le(p, e[i].start);
        oofs_put32le(p + 4, e[i].count);
    }
}

int oofs_hdr_decode(const uint8_t *b, struct oofs_hdr *h)
{
    uint16_t i;

    memset(h, 0, sizeof *h);
    if (memcmp(b + H_MAGIC, magic, 4) != 0)
        return OOFS_ENOTOOFS;
    h->version = oofs_get16le(b + H_VERSION);
    if (oofs_crc32(0, b, H_CRC) != oofs_get32le(b + H_CRC))
        return OOFS_ECORRUPT;
    if (h->version != OOFS_VERSION)
        return OOFS_EVERSION;
    h->block_shift = b[H_BSHIFT];
    h->node_shift = b[H_NSHIFT];
    h->name_encoding = b[H_ENCODING];
    h->copy = b[H_COPY];
    h->volume_flags = oofs_get16le(b + H_FLAGS);
    h->total_blocks = oofs_get32le(b + H_TOTAL);
    h->free_blocks = oofs_get32le(b + H_FREE);
    h->next_id = oofs_get32le(b + H_NEXTID);
    h->change = oofs_get32le(b + H_CHANGE);
    h->file_count = oofs_get32le(b + H_FILES);
    h->folder_count = oofs_get32le(b + H_FOLDERS);
    h->created = oofs_get32le(b + H_CREATED);
    h->modified = oofs_get32le(b + H_MODIFIED);
    h->checked = oofs_get32le(b + H_CHECKED);
    memcpy(h->writer, b + H_WRITER, 4);
    h->reserved34 = oofs_get32le(b + H_RES34);
    h->bitmap_start = oofs_get32le(b + H_BMSTART);
    h->bitmap_blocks = oofs_get32le(b + H_BMBLOCKS);
    h->log_start = oofs_get32le(b + H_LOGSTART);
    h->log_blocks = oofs_get32le(b + H_LOGBLOCKS);
    h->extents_length = oofs_get32le(b + H_EXTLEN);
    get_extents(b + H_EXTEXT, h->extents_extents);
    h->catalog_length = oofs_get32le(b + H_CATLEN);
    get_extents(b + H_CATEXT, h->catalog_extents);
    h->name_length = b[H_NAMELEN];
    memcpy(h->name, b + H_NAME, OOFS_VOLNAME_MAX);
    h->reserved_ok = 1;
    for (i = H_RES110; i < H_CRC; i++)
        if (b[i])
            h->reserved_ok = 0;
    return OOFS_OK;
}

void oofs_hdr_encode(const struct oofs_hdr *h, uint8_t *b)
{
    memset(b, 0, OOFS_HDR_SIZE);
    memcpy(b + H_MAGIC, magic, 4);
    oofs_put16le(b + H_VERSION, h->version);
    b[H_BSHIFT] = h->block_shift;
    b[H_NSHIFT] = h->node_shift;
    b[H_ENCODING] = h->name_encoding;
    b[H_COPY] = h->copy;
    oofs_put16le(b + H_FLAGS, h->volume_flags);
    oofs_put32le(b + H_TOTAL, h->total_blocks);
    oofs_put32le(b + H_FREE, h->free_blocks);
    oofs_put32le(b + H_NEXTID, h->next_id);
    oofs_put32le(b + H_CHANGE, h->change);
    oofs_put32le(b + H_FILES, h->file_count);
    oofs_put32le(b + H_FOLDERS, h->folder_count);
    oofs_put32le(b + H_CREATED, h->created);
    oofs_put32le(b + H_MODIFIED, h->modified);
    oofs_put32le(b + H_CHECKED, h->checked);
    memcpy(b + H_WRITER, h->writer, 4);
    oofs_put32le(b + H_RES34, h->reserved34);
    oofs_put32le(b + H_BMSTART, h->bitmap_start);
    oofs_put32le(b + H_BMBLOCKS, h->bitmap_blocks);
    oofs_put32le(b + H_LOGSTART, h->log_start);
    oofs_put32le(b + H_LOGBLOCKS, h->log_blocks);
    oofs_put32le(b + H_EXTLEN, h->extents_length);
    put_extents(b + H_EXTEXT, h->extents_extents);
    oofs_put32le(b + H_CATLEN, h->catalog_length);
    put_extents(b + H_CATEXT, h->catalog_extents);
    b[H_NAMELEN] = h->name_length;
    memcpy(b + H_NAME, h->name, OOFS_VOLNAME_MAX);
    oofs_put32le(b + H_CRC, oofs_crc32(0, b, H_CRC));
}

/* ---- The checks ---- */

#define MAX_AREAS (3 + 2 * OOFS_HDR_EXTENTS)

struct area { uint32_t start, count; };

/* A tree's extents: used ones first, unused (0, 0) after; returns the blocks they cover, or sets *bad. */
static uint32_t tree_blocks(const struct oofs_extent *e, int *bad)
{
    uint32_t sum = 0;
    int i, ended = 0;

    for (i = 0; i < OOFS_HDR_EXTENTS; i++) {
        if (e[i].count == 0) {
            if (e[i].start != 0)
                *bad = 1;
            ended = 1;
        } else {
            if (ended || sum + e[i].count < sum)
                *bad = 1;
            sum += e[i].count;
        }
    }
    return sum;
}

static int fail(const char **why, const char *msg)
{
    if (why)
        *why = msg;
    return OOFS_ECORRUPT;
}

int oofs_hdr_check(const struct oofs_hdr *h, uint32_t device_sectors, const char **why)
{
    struct area a[MAX_AREAS];
    uint32_t bsize, nsize, bits, head, blocks;
    int n = 0, i, j, bad = 0;

    if (h->block_shift < OOFS_BLOCK_SHIFT_MIN || h->block_shift > OOFS_BLOCK_SHIFT_MAX)
        return fail(why, "block_shift out of range");
    if (h->node_shift < OOFS_NODE_SHIFT_MIN || h->node_shift > OOFS_NODE_SHIFT_MAX)
        return fail(why, "node_shift out of range");
    if (h->name_encoding != 0)
        return fail(why, "name_encoding isn't 0 (Latin-1)");
    if (h->copy > 1)
        return fail(why, "copy isn't 0 or 1");
    if (h->volume_flags & ~OOFS_VF_KNOWN)
        return fail(why, "reserved volume_flags bits set");
    if (h->reserved34 != 0 || !h->reserved_ok)
        return fail(why, "reserved bytes aren't 0");
    bsize = 1UL << h->block_shift;
    nsize = 1UL << h->node_shift;
    head = oofs_head_blocks(h->block_shift);
    if (h->total_blocks < head + 2)
        return fail(why, "total_blocks too small");
    if (h->total_blocks > (0xFFFFFFFFUL >> (h->block_shift - OOFS_SECTOR_SHIFT)))
        return fail(why, "the volume passes a 32-bit sector number");
    if (device_sectors && (h->total_blocks << (h->block_shift - OOFS_SECTOR_SHIFT)) > device_sectors)
        return fail(why, "the volume is larger than its device");
    if (h->free_blocks > h->total_blocks)
        return fail(why, "free_blocks over total_blocks");
    if (h->next_id < OOFS_FIRST_ID)
        return fail(why, "next_id under 16");
    bits = bsize * 8;
    if (h->bitmap_blocks != h->total_blocks / bits + (h->total_blocks % bits != 0))
        return fail(why, "bitmap_blocks isn't the bitmap's size");
    if (h->log_blocks != 0 && h->log_blocks < (16 * nsize + bsize - 1) / bsize)
        return fail(why, "log_blocks under 16 nodes");
    if (oofs_name_check(h->name, h->name_length, OOFS_VOLNAME_MAX))
        return fail(why, "the volume name breaks the name rules");
    for (i = h->name_length; i < OOFS_VOLNAME_MAX; i++)
        if (h->name[i])
            return fail(why, "bytes past the volume name aren't 0");

    /* The trees' lengths: a multiple of N and of B, equal to their blocks (the catalog's beyond 8 extents are in
     * the extents tree: its header extents then are all used and cover less). */
    blocks = tree_blocks(h->extents_extents, &bad);
    if (bad || h->extents_length == 0 || h->extents_length % nsize || h->extents_length % bsize
        || h->extents_length >> h->block_shift != blocks)
        return fail(why, "the extents tree's length or extents are wrong");
    blocks = tree_blocks(h->catalog_extents, &bad);
    if (bad || h->catalog_length == 0 || h->catalog_length % nsize || h->catalog_length % bsize)
        return fail(why, "the catalog's length or extents are wrong");
    if (h->catalog_length >> h->block_shift != blocks
        && (h->catalog_length >> h->block_shift < blocks || h->catalog_extents[OOFS_HDR_EXTENTS - 1].count == 0))
        return fail(why, "the catalog's length isn't its extents' blocks");

    /* Every area inside the volume, none overlapping another. */
    a[n].start = 0; a[n++].count = head;
    a[n].start = h->total_blocks - 1; a[n++].count = 1;
    a[n].start = h->bitmap_start; a[n++].count = h->bitmap_blocks;
    if (h->log_blocks) {
        a[n].start = h->log_start; a[n++].count = h->log_blocks;
    } else if (h->log_start) {
        return fail(why, "log_start without a log");
    }
    for (i = 0; i < OOFS_HDR_EXTENTS; i++) {
        if (h->extents_extents[i].count) {
            a[n].start = h->extents_extents[i].start; a[n++].count = h->extents_extents[i].count;
        }
        if (h->catalog_extents[i].count) {
            a[n].start = h->catalog_extents[i].start; a[n++].count = h->catalog_extents[i].count;
        }
    }
    for (i = 0; i < n; i++)
        if (a[i].start > h->total_blocks || a[i].count > h->total_blocks - a[i].start)
            return fail(why, "an area passes the volume's end");
    for (i = 0; i < n; i++)
        for (j = i + 1; j < n; j++)
            if (a[i].start < a[j].start + a[j].count && a[j].start < a[i].start + a[i].count)
                return fail(why, "two areas overlap");
    return OOFS_OK;
}

/* ---- I/O ---- */

int oofs_hdr_read(struct oofs *v, uint32_t lba, struct oofs_hdr *h)
{
    int err = oofs_read_sectors(v, lba, 1, v->sec);
    if (err)
        return err;
    return oofs_hdr_decode(v->sec, h);
}

int oofs_hdr_write(struct oofs *v, const struct oofs_hdr *h, uint8_t copy)
{
    oofs_hdr_encode(h, v->sec);
    v->sec[H_COPY] = copy;
    oofs_put32le(v->sec + H_CRC, oofs_crc32(0, v->sec, H_CRC));
    return oofs_write_sectors(v, copy ? oofs_alt_sector(h->total_blocks, h->block_shift) : OOFS_HDR_SECTOR,
                              1, v->sec);
}

int oofs_hdr_find_alt(struct oofs *v, struct oofs_hdr *h, uint32_t *lba)
{
    uint32_t last = 0, s;
    int shift, err;

    for (shift = OOFS_BLOCK_SHIFT_MAX; shift >= OOFS_BLOCK_SHIFT_MIN; shift--) {
        s = (v->dev->sectors >> (shift - OOFS_SECTOR_SHIFT)) << (shift - OOFS_SECTOR_SHIFT);
        if (s <= OOFS_HDR_SECTOR + 1 || s - 1 == last)
            continue;
        last = s - 1;
        err = oofs_hdr_read(v, last, h);
        if (err == OOFS_EIO)
            return err;
        if (err || h->copy != 1 || oofs_hdr_check(h, v->dev->sectors, 0)
            || oofs_alt_sector(h->total_blocks, h->block_shift) != last)
            continue;
        *lba = last;
        return OOFS_OK;
    }
    return OOFS_ECORRUPT;
}
