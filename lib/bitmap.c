/* bitmap.c: the allocation bitmap (spec/format.md, "The allocation bitmap"): a bit a block, 1 in use. One sector
 * of it is cached in the context. */
#include "oofs.h"

#define BITS_PER_SECTOR (OOFS_SECTOR * 8UL)

int oofs_bm_flush(struct oofs *v)
{
    int err;

    if (!v->bm_dirty)
        return OOFS_OK;
    err = oofs_write_sectors(v, v->bm_lba, 1, v->bm);
    if (err)
        return err;
    v->bm_dirty = 0;
    return OOFS_OK;
}

/* Load the bitmap sector that holds block's bit; returns the bit's byte through *byte. */
static int bm_load(struct oofs *v, uint32_t block, uint16_t *byte)
{
    uint32_t lba = (v->hdr.bitmap_start << (v->hdr.block_shift - OOFS_SECTOR_SHIFT)) + block / BITS_PER_SECTOR;
    int err;

    *byte = (uint16_t)((block % BITS_PER_SECTOR) >> 3);
    if (lba == v->bm_lba)
        return OOFS_OK;
    err = oofs_bm_flush(v);
    if (err)
        return err;
    v->bm_lba = 0;
    err = oofs_read_sectors(v, lba, 1, v->bm);
    if (err)
        return err;
    v->bm_lba = lba;
    return OOFS_OK;
}

static int writable(struct oofs *v)
{
    if (v->mounted == 0)
        return OOFS_EBUSY;
    return v->mounted == 2 ? OOFS_OK : OOFS_EROFS;
}

int oofs_bm_get(struct oofs *v, uint32_t block, uint8_t *used)
{
    uint16_t byte;
    int err;

    if (!v->mounted)
        return OOFS_EBUSY;
    if (block >= v->hdr.total_blocks)
        return OOFS_EINVAL;
    err = bm_load(v, block, &byte);
    if (err)
        return err;
    *used = (uint8_t)((v->bm[byte] >> (block & 7)) & 1);
    return OOFS_OK;
}

/* Check that a run's bits are all want (0 or 1); then, if set, write them as !want. */
static int bm_run(struct oofs *v, uint32_t start, uint32_t count, uint8_t want, uint8_t set)
{
    uint32_t b = start, end = start + count;
    uint16_t byte;
    int err;

    while (b < end) {
        err = bm_load(v, b, &byte);
        if (err)
            return err;
        if ((b & 7) == 0 && end - b >= 8) {
            if (v->bm[byte] != (want ? 0xFF : 0x00))
                return OOFS_ECORRUPT;
            if (set) {
                v->bm[byte] = want ? 0x00 : 0xFF;
                v->bm_dirty = 1;
            }
            b += 8;
        } else {
            uint8_t m = (uint8_t)(1u << (b & 7));
            if (((v->bm[byte] & m) != 0) != want)
                return OOFS_ECORRUPT;
            if (set) {
                v->bm[byte] ^= m;
                v->bm_dirty = 1;
            }
            b++;
        }
    }
    return OOFS_OK;
}

static int bm_change(struct oofs *v, uint32_t start, uint32_t count, uint8_t want)
{
    int err = writable(v);

    if (err)
        return err;
    if (count == 0 || start >= v->hdr.total_blocks || count > v->hdr.total_blocks - start)
        return OOFS_EINVAL;
    err = bm_run(v, start, count, want, 0);
    if (err)
        return err;
    err = bm_run(v, start, count, want, 1);
    if (err)
        return err;
    if (want)
        v->hdr.free_blocks += count;
    else
        v->hdr.free_blocks -= count;
    v->hdr_dirty = 1;
    return OOFS_OK;
}

int oofs_bm_mark(struct oofs *v, uint32_t start, uint32_t count)
{
    return bm_change(v, start, count, 0);
}

int oofs_bm_free(struct oofs *v, uint32_t start, uint32_t count)
{
    int err = bm_change(v, start, count, 1);

    if (!err && start < v->bm_hint)
        v->bm_hint = start;
    if (!err)
        v->tx_freed = 1;                /* not to be given to a stream's bytes until durable (log.c) */
    return err;
}

/* Find the first free run in [from, to) at least min long, ending its length at max. */
static int bm_find(struct oofs *v, uint32_t from, uint32_t to, uint32_t min, uint32_t max,
                   uint32_t *start, uint32_t *got)
{
    uint32_t b = from, run = 0;
    uint16_t byte;
    int err;

    while (b < to) {
        err = bm_load(v, b, &byte);
        if (err)
            return err;
        if ((b & 7) == 0 && to - b >= 8 && v->bm[byte] == 0xFF) {
            if (run >= min)
                break;
            run = 0;
            b += 8;
            continue;
        }
        if (v->bm[byte] & (1u << (b & 7))) {
            if (run >= min)
                break;
            run = 0;
        } else if (++run == max) {
            b++;
            break;
        }
        b++;
    }
    if (run < min)
        return OOFS_ENOSPC;
    *start = b - run;
    *got = run;
    return OOFS_OK;
}

int oofs_bm_alloc(struct oofs *v, uint32_t hint, uint32_t min, uint32_t max, uint32_t *start, uint32_t *got)
{
    uint32_t total = v->hdr.total_blocks, end;
    int err = writable(v);

    if (err)
        return err;
    if (min == 0 || max < min)
        return OOFS_EINVAL;
    if (min > v->hdr.free_blocks)
        return OOFS_ENOSPC;
    if (hint >= total)
        hint = 0;
    err = bm_find(v, hint, total, min, max, start, got);
    if (err == OOFS_ENOSPC && hint) {
        end = total - hint > max ? hint + max : total;
        err = bm_find(v, 0, end, min, max, start, got);
    }
    if (err)
        return err;
    err = oofs_bm_mark(v, *start, *got);
    if (err)
        return err;
    v->bm_hint = *start + *got;
    return OOFS_OK;
}

int oofs_bm_count_free(struct oofs *v, uint32_t *count)
{
    static const uint8_t ones[16] = { 0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4 };
    uint32_t b = 0, total = v->hdr.total_blocks, used = 0;
    uint16_t byte;
    uint8_t x;
    int err;

    if (!v->mounted)
        return OOFS_EBUSY;
    while (b < total) {
        err = bm_load(v, b, &byte);
        if (err)
            return err;
        x = v->bm[byte];
        if (total - b < 8)
            x &= (uint8_t)((1u << (total - b)) - 1);
        used += ones[x & 15] + ones[x >> 4];
        b += 8;
    }
    *count = total - used;
    return OOFS_OK;
}
