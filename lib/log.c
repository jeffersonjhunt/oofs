/* log.c: the intent log (spec/format.md, "The intent log"; point 46, raised at F6): crash safety.
 *
 * Every call that changes the volume is a transaction. While it is open, its writes to anything but a stream's
 * bytes (the trees' nodes, the bitmap, the headers) go to the log instead of their places, each sector once (a
 * sector written again overwrites its copy); a read of a sector the log holds gets the log's latest copy. At its
 * end the call commits: the bitmap's cached sector, the trees' header records and the volume header go into the
 * transaction too, and after its sectors a descriptor: the generation, a sequence number,
 * each sector's home and a CRC-32C over the descriptor and the sectors (not the header's CRC-32, which can't see
 * a sector that ends in its own CRC-32, as a header copy does). The descriptor makes the transaction count;
 * a crash before the whole of it and its sectors are on the disk leaves a CRC that fails, and the transaction
 * never happened. Nothing is written in place, so a call that fails part way is undone by forgetting its sectors
 * and reading the header and the trees' header records again.
 *
 * The log's transactions are written to their places (a checkpoint) when it fills, at unmount and at a mount
 * after a crash: a barrier, each sector's latest copy to its home, a barrier, and the log's header given the next
 * generation, which makes every transaction in it old, and a barrier. A crash during a checkpoint replays the log
 * again.
 *
 * A transaction needs no barrier of its own: a descriptor whose sectors didn't all reach the disk fails its CRC,
 * and the mount replays the transactions in order up to the first that fails, so a crash keeps the calls up to
 * some point, each whole. Two orders need one: a stream's bytes that the transaction brings inside its length (in
 * blocks it allocated, or past the old length in the last) must be on the disk before the descriptor (fresh),
 * and after a committed transaction that freed blocks or shrank a stream, no stream's bytes are brought inside a
 * length (nor blocks given to them) until a barrier has made it durable (freed): else a crash that loses it could
 * hand the bytes to the stream or file that had those places. oofs_sync is a barrier.
 *
 * The context keeps each log sector's home (log_map, OOFS_LOG_SLOTS of them, 2 KiB): the library uses the log's
 * first OOFS_LOG_SLOTS sectors at most. An index of the homes (log_index, 64 bytes; point 53) has a bit for each
 * home modulo 512, set when a home goes into log_map and cleared only when the log is emptied: a read or a write
 * of sectors whose bits are all clear doesn't search log_map, and a read that must searches it from its end,
 * stopping once it has the latest copy of each sector whose bit is set. At worst (every bit set, or a bit set for a
 * sector the log doesn't hold) the search is the whole of log_map, as without the index. The index is memory only:
 * nothing on the disk changes, and a mount's scan of the log builds it again. */
#include <string.h>
#include "oofs_int.h"

#define TX_HDR      24      /* the descriptor's fields before the homes */
#define LH_CRC      508     /* the log header's CRC, and the descriptor's in its last sector */

static const uint8_t lg_magic[4] = { 'O', 'O', 'L', 'G' };
static const uint8_t tx_magic[4] = { 'O', 'O', 'T', 'X' };

static int dev_read(struct oofs *v, uint32_t lba, uint32_t count, void *buf)
{
    return v->dev->read(v->dev->user, lba, count, buf) ? OOFS_EIO : OOFS_OK;
}

static int dev_write(struct oofs *v, uint32_t lba, uint32_t count, const void *buf)
{
    return v->dev->write(v->dev->user, lba, count, buf) ? OOFS_EIO : OOFS_OK;
}

/* ---- The index of the log's homes ---- */

#define IX_BITS     (8u * OOFS_LOG_INDEX)

static int ix_has(const struct oofs *v, uint32_t t)
{
    t &= IX_BITS - 1;
    return (v->log_index[t >> 3] >> (t & 7)) & 1;
}

/* Log sector i's home is t (not 0): log_map, the index, and the least and greatest home. */
static void ix_put(struct oofs *v, uint16_t i, uint32_t t)
{
    v->log_map[i] = t;
    v->log_index[(t & (IX_BITS - 1)) >> 3] |= (uint8_t)(1u << (t & 7));
    if (t < v->log_lo)
        v->log_lo = t;
    if (t > v->log_hi)
        v->log_hi = t;
}

/* The log emptied: no homes. */
static void ix_clear(struct oofs *v)
{
    memset(v->log_index, 0, sizeof v->log_index);
    v->log_lo = 0xFFFFFFFFUL;
    v->log_hi = 0;
}

/* Whether any of count sectors from lba may be in the log: 0 means none is. */
static int ix_any(const struct oofs *v, uint32_t lba, uint32_t count)
{
    uint32_t s;

    if (lba > v->log_hi || lba + count <= v->log_lo)
        return 0;
    if (count >= IX_BITS)
        return 1;
    for (s = 0; s < count; s++)
        if (ix_has(v, lba + s))
            return 1;
    return 0;
}

void oofs_log_setup(struct oofs *v)
{
    uint8_t ss = (uint8_t)(v->hdr.block_shift - OOFS_SECTOR_SHIFT);
    uint32_t secs = v->hdr.log_blocks > ((uint32_t)OOFS_LOG_SLOTS >> ss) ? OOFS_LOG_SLOTS : v->hdr.log_blocks << ss;

    v->log_lba = v->hdr.log_start << ss;
    v->log_lim = (uint16_t)(secs >= 8 ? secs : 0);
    /* the descriptor holds a home for every sector the log could give a transaction, and its CRC */
    v->log_desc = (uint16_t)(v->log_lim ? (TX_HDR + 4UL * v->log_lim + 4 + OOFS_SECTOR - 1) / OOFS_SECTOR : 0);
    v->log_gen = v->log_seq = 0;
    v->log_done = v->log_end = (uint16_t)(v->log_lim ? 1 : 0);
    ix_clear(v);
    v->log_replayed = 0;
    v->tx_depth = 0;
    v->tx_full = v->tx_freed = v->freed = v->fresh = v->direct = 0;
    v->tx_err = 0;
}

void oofs_log_off(struct oofs *v)
{
    v->log_lim = 0;
    v->log_done = v->log_end = 0;
    v->tx_depth = 0;
}

/* ---- Reading and writing through the log ---- */

/* Up to 32 sectors from lba: the latest copy of each the log holds, found from the log's end. want has a bit for
 * each sector whose index bit is set; the search stops when it has found them all. */
static int overlay_run(struct oofs *v, uint32_t lba, uint8_t count, uint8_t *buf)
{
    uint32_t want = 0, t;
    uint16_t i;
    uint8_t s;
    int err;

    for (s = 0; s < count; s++)
        if (ix_has(v, lba + s))
            want |= (uint32_t)1 << s;
    for (i = v->log_end; want && i > 1; i--) {
        t = v->log_map[i - 1];
        if (t && t - lba < count && (want >> (t - lba) & 1)) {
            err = dev_read(v, v->log_lba + i - 1, 1, buf + ((t - lba) << OOFS_SECTOR_SHIFT));
            if (err)
                return err;
            want &= ~((uint32_t)1 << (t - lba));
        }
    }
    return OOFS_OK;
}

int oofs_log_overlay(struct oofs *v, uint32_t lba, uint32_t count, uint8_t *buf)
{
    uint32_t n;
    int err;

    if (lba > v->log_hi || lba + count <= v->log_lo)
        return OOFS_OK;
    while (count) {
        n = count < 32 ? count : 32;
        err = overlay_run(v, lba, (uint8_t)n, buf);
        if (err)
            return err;
        lba += n;
        count -= n;
        buf += n << OOFS_SECTOR_SHIFT;
    }
    return OOFS_OK;
}

void oofs_log_forget(struct oofs *v, uint32_t lba, uint32_t count)
{
    uint16_t i;

    if (!ix_any(v, lba, count))
        return;
    for (i = 1; i < v->log_end; i++)
        if (v->log_map[i] - lba < count)
            v->log_map[i] = 0;
}

/* Each sector to the open transaction's copy of it, or to a new one at the log's end; sectors that land in
 * consecutive log sectors go in one write. */
int oofs_log_write(struct oofs *v, uint32_t lba, uint32_t count, const uint8_t *buf)
{
    uint16_t from = (uint16_t)(v->log_done + v->log_desc), i, p = 0, run = 0;
    uint32_t s, at = 0, t;
    int err;

    if (v->tx_full)
        return OOFS_ENOSPC;
    for (s = 0; s < count; s++) {
        t = lba + s;
        i = from;                       /* not in the log, if its index bit is clear */
        if (ix_has(v, t))
            for (i = v->log_end; i > from && v->log_map[i - 1] != t; i--)
                ;
        if (i <= from && v->log_end >= v->log_lim)
            i = 0;                      /* no room */
        else if (i <= from)
            i = (uint16_t)(v->log_end + 1);
        if (run && i != p + run + 1) {
            err = dev_write(v, v->log_lba + p, run, buf + (at << OOFS_SECTOR_SHIFT));
            if (err)
                return err;
            run = 0;
        }
        if (!i) {
            v->tx_full = 1;             /* the transaction outgrew the log: undone at its end */
            return OOFS_ENOSPC;
        }
        if (i == v->log_end + 1) {
            ix_put(v, v->log_end, t);
            v->log_end++;
        }
        if (!run) {
            p = (uint16_t)(i - 1);
            at = s;
        }
        run++;
    }
    return run ? dev_write(v, v->log_lba + p, run, buf + (at << OOFS_SECTOR_SHIFT)) : OOFS_OK;
}

/* ---- Descriptors ---- */

/* Sector j of the open transaction's descriptor, n sectors from log_done + log_desc, into v->sec (its CRC not
 * yet). */
static void desc_build(struct oofs *v, uint16_t j, uint32_t n)
{
    uint8_t *b = v->sec;
    uint32_t o, k, first = v->log_done + v->log_desc;

    memset(b, 0, OOFS_SECTOR);
    if (j == 0) {
        memcpy(b, tx_magic, 4);
        oofs_put16le(b + 4, 0);
        oofs_put16le(b + 6, v->log_desc);
        oofs_put32le(b + 8, v->log_gen);
        oofs_put32le(b + 12, v->log_seq);
        oofs_put32le(b + 16, n);
    }
    for (o = 0; o < OOFS_SECTOR; o += 4) {
        k = (uint32_t)j * OOFS_SECTOR + o;
        if (k >= TX_HDR && (k - TX_HDR) / 4 < n)
            oofs_put32le(b + o, v->log_map[first + (k - TX_HDR) / 4]);
    }
}

/* The CRC of a transaction at log sector pos: its descriptor (to its last sector's CRC) and its n sectors after
 * it. The descriptor's sectors are built (the open one's), or read from the log, the CRC they hold in *stored. */
static int tx_crc(struct oofs *v, int build, uint16_t pos, uint32_t n, uint32_t *crc, uint32_t *stored)
{
    uint16_t j, D = v->log_desc;
    uint32_t i, c = 0;
    int err;

    for (j = 0; j < D; j++) {
        if (build) {
            desc_build(v, j, n);
        } else {
            err = dev_read(v, v->log_lba + pos + j, 1, v->sec);
            if (err)
                return err;
            if (j + 1 == D)
                *stored = oofs_get32le(v->sec + LH_CRC);
        }
        c = oofs_crc32c(c, v->sec, j + 1 < D ? OOFS_SECTOR : LH_CRC);
    }
    for (i = 0; i < n; i++) {
        err = dev_read(v, v->log_lba + pos + D + i, 1, v->sec);
        if (err)
            return err;
        c = oofs_crc32c(c, v->sec, OOFS_SECTOR);
    }
    *crc = c;
    return OOFS_OK;
}

/* ---- Finding the log's transactions (mount, fsck) ---- */

int oofs_log_scan(struct oofs *v)
{
    uint8_t *b = v->sec;
    uint16_t pos = 1, D = v->log_desc, j;
    uint32_t n, crc, stored = 0, k, t, i, secs = v->dev->sectors;
    int err;

    if (!v->log_lim)
        return OOFS_OK;
    err = dev_read(v, v->log_lba, 1, b);
    if (err)
        return err;
    /* the header: its generation, or 0 for a log never emptied (mkfs.oofs zeroes it) */
    v->log_gen = !memcmp(b, lg_magic, 4) && oofs_get16le(b + 4) == 0
                 && oofs_get32le(b + LH_CRC) == oofs_crc32c(0, b, LH_CRC) ? oofs_get32le(b + 8) : 0;
    v->log_seq = 0;
    for (;;) {
        if ((uint32_t)pos + D >= v->log_lim)
            break;
        err = dev_read(v, v->log_lba + pos, 1, b);
        if (err)
            return err;
        n = oofs_get32le(b + 16);
        if (memcmp(b, tx_magic, 4) || oofs_get16le(b + 4) != 0 || oofs_get16le(b + 6) != D
            || oofs_get32le(b + 8) != v->log_gen || oofs_get32le(b + 12) != v->log_seq || n == 0
            || n > (uint32_t)v->log_lim - pos - D)
            break;
        err = tx_crc(v, 0, pos, n, &crc, &stored);
        if (err)
            return err;
        if (crc != stored)
            break;
        /* sound: its homes, each a sector of the volume outside the log */
        for (j = 0, i = 0; j < D && i < n; j++) {
            err = dev_read(v, v->log_lba + pos + j, 1, b);
            if (err)
                return err;
            for (k = j ? 0 : TX_HDR; k + 4 <= OOFS_SECTOR && i < n; k += 4, i++) {
                t = oofs_get32le(b + k);
                if (t < OOFS_HDR_SECTOR || t >= secs || (t >= v->log_lba && t - v->log_lba < v->log_lim))
                    return OOFS_ECORRUPT;
                ix_put(v, (uint16_t)(pos + D + i), t);
            }
        }
        for (j = 0; j < D; j++)
            v->log_map[pos + j] = 0;
        pos = (uint16_t)(pos + D + n);
        v->log_seq++;
        v->log_replayed++;
    }
    v->log_done = v->log_end = pos;
    return OOFS_OK;
}

/* ---- Checkpoints ---- */

int oofs_log_checkpoint(struct oofs *v)
{
    uint8_t *b = v->sec;
    uint16_t i, j;
    uint32_t t;
    int err;

    if (!v->log_lim || v->log_done <= 1)
        return OOFS_OK;
    if (v->log_end != v->log_done)
        return OOFS_EBUSY;              /* a transaction is open */
    err = oofs_barrier(v);
    for (i = 1; !err && i < v->log_done; i++) {
        t = v->log_map[i];
        if (!t)
            continue;
        for (j = (uint16_t)(i + 1); j < v->log_done && v->log_map[j] != t; j++)
            ;
        if (j < v->log_done)
            continue;                   /* a later copy goes home instead */
        err = dev_read(v, v->log_lba + i, 1, b);
        if (!err)
            err = dev_write(v, t, 1, b);
    }
    if (!err)
        err = oofs_barrier(v);
    if (err)
        return err;
    /* every transaction in the log is home: the next generation makes them old */
    return oofs_log_reset(v);
}

int oofs_log_reset(struct oofs *v)
{
    uint8_t *b = v->sec;
    int err;

    memset(b, 0, OOFS_SECTOR);
    memcpy(b, lg_magic, 4);
    oofs_put32le(b + 8, v->log_gen + 1);
    oofs_put32le(b + LH_CRC, oofs_crc32c(0, b, LH_CRC));
    err = dev_write(v, v->log_lba, 1, b);
    /* and on the disk before the next generation's first transaction writes over the last one's: else a crash
     * could replay the old generation's first transactions alone, older copies over the homes just written */
    if (!err)
        err = oofs_barrier(v);
    if (err)
        return err;
    v->log_gen++;
    v->log_seq = 0;
    v->log_done = v->log_end = 1;
    ix_clear(v);
    v->xsec_lba = 0;                    /* v->sec was used */
    return OOFS_OK;
}

/* ---- Transactions ---- */

/* What a commit writes besides the call's own sectors: the trees' header records, the bitmap's sector, the
 * header. */
static int tx_flush(struct oofs *v)
{
    int err = oofs_tree_flush(v, &v->cat);

    if (!err)
        err = oofs_tree_flush(v, &v->ext);
    if (!err)
        err = oofs_bm_flush(v);
    if (!err && v->hdr_dirty) {
        err = oofs_hdr_write(v, &v->hdr, 0);
        if (!err)
            v->hdr_dirty = 0;
    }
    return err;
}

static int tx_commit(struct oofs *v)
{
    uint16_t pos = v->log_done, j, D = v->log_desc;
    uint32_t n, crc, stored;
    int err = tx_flush(v);

    if (err)
        return err;
    if (!v->log_lim)
        return OOFS_OK;
    if (v->tx_full)
        return OOFS_ENOSPC;
    n = (uint32_t)v->log_end - pos - D;
    if (n == 0) {
        v->log_end = pos;
        return OOFS_OK;
    }
    if (v->fresh) {
        /* a stream's bytes in blocks this transaction allocated reach the disk before it does */
        err = oofs_barrier(v);
        if (err)
            return err;
    }
    err = tx_crc(v, 1, pos, n, &crc, &stored);
    for (j = 0; !err && j < D; j++) {
        desc_build(v, j, n);
        if (j + 1 == D)
            oofs_put32le(v->sec + LH_CRC, crc);
        err = dev_write(v, v->log_lba + pos + j, 1, v->sec);
    }
    if (err)
        return err;
    v->xsec_lba = 0;
    v->log_done = v->log_end;
    v->log_seq++;
    if (v->tx_freed)
        v->freed = 1;
    return OOFS_OK;
}

/* Undo the open transaction: its sectors forgotten, and what the context holds of the volume read again. */
static int tx_undo(struct oofs *v)
{
    int err;

    if (v->log_end == v->log_done + v->log_desc && !v->bm_dirty && !v->hdr_dirty && !v->cat.dirty
        && !v->ext.dirty) {
        v->log_end = v->log_done;       /* nothing changed */
        return OOFS_OK;
    }
    v->log_end = v->log_done;
    v->bm_lba = 0;
    v->bm_dirty = 0;
    v->hdr_dirty = 0;
    oofs_xc_forget(v);
    err = oofs_hdr_read(v, OOFS_HDR_SECTOR, &v->hdr);
    if (!err)
        err = oofs_trees_load(v);
    return err;
}

int oofs_tx_begin(struct oofs *v)
{
    int err;

    v->tx_undone = 0;
    if (v->tx_depth++)
        return OOFS_OK;
    oofs_forget(v);
    v->tx_full = v->tx_freed = v->fresh = 0;
    v->tx_err = 0;
    if (v->mounted != 2 || !v->log_lim)
        return OOFS_OK;
    if (v->log_lim - v->log_done < v->log_lim / 2) {
        /* under half the log is left: it is emptied first */
        err = oofs_log_checkpoint(v);
        if (err) {
            v->tx_depth--;
            return err;
        }
    }
    v->log_end = (uint16_t)(v->log_done + v->log_desc);
    memset(&v->log_map[v->log_done], 0, (size_t)v->log_desc * sizeof v->log_map[0]);    /* its descriptor */
    return OOFS_OK;
}

/* The outermost transaction closed, still open (tx_depth 1) while its last writes go to the log. */
static int tx_close(struct oofs *v, int err, int keep)
{
    uint8_t full, was_empty;
    int e;

    if (!v->log_lim) {
        /* no log: nothing to undo with; what the call did is flushed */
        e = tx_flush(v);
        return err ? err : e;
    }
    if (keep && !v->tx_err && !v->tx_full) {
        e = tx_commit(v);
        if (!e)
            return err;
        if (!v->tx_full) {
            v->tx_undone = 1;
            tx_undo(v);
            return e;
        }
    }
    full = v->tx_full;
    was_empty = v->log_done == 1;
    v->tx_undone = 1;
    if (!err)
        err = v->tx_err ? v->tx_err : OOFS_ENOSPC;
    e = tx_undo(v);
    if (e)
        return e;
    if (!full)
        return err;
    if (was_empty)
        return OOFS_ENOSPC;             /* larger than the whole log */
    v->tx_depth = 0;
    e = oofs_log_checkpoint(v);
    return e ? e : OOFS_EAGAIN;
}

int oofs_tx_end(struct oofs *v, int err, int keep)
{
    if (!v->tx_depth)
        return err;
    if (v->tx_depth > 1) {
        /* a call inside a group: its failure undoes the group */
        v->tx_depth--;
        if ((!keep || v->tx_full) && !v->tx_err)
            v->tx_err = (int16_t)(err ? err : OOFS_ENOSPC);
        return err;
    }
    v->tx_undone = 0;
    if (v->mounted == 2)
        err = tx_close(v, err, keep);
    v->tx_depth = 0;
    oofs_forget(v);
    return err;
}

int oofs_begin(struct oofs *v)
{
    if (!v->mounted)
        return OOFS_EBUSY;
    return oofs_tx_begin(v);
}

int oofs_end(struct oofs *v, int err)
{
    if (!v->tx_depth)
        return OOFS_EINVAL;
    return oofs_tx_end(v, err, err == 0);
}
