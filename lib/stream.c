/* stream.c: streams (spec/format.md, "Extents and streams", "The extents overflow tree"): a file's data or
 * attribute stream, or a tree's own blocks. A stream's first extents are in its record (3 data, 1 attribute) or
 * in the volume header (8 a tree); the rest, for a file or the catalog, in the extents overflow tree under (id,
 * fork, position). The extents tree has only the header's 8: it never needs itself to be found.
 *
 * The overflow tree is searched a sector at a time through v->xsec, without a node buffer: the catalog's own
 * overflow extents are looked up in the middle of a catalog change, when both node buffers are taken. The
 * overflow record last found is kept in v->xc, so that a stream read or written in order searches once for each
 * 8 extents; any change to the extents tree forgets it.
 *
 * A stream's bytes go straight between the caller's buffer and the device, whole sectors at a time; a sector
 * written in part is read, changed and written through v->sec; zeros are written from the node buffer. */
#include <string.h>
#include "oofs_int.h"

#define XKEY        10      /* the extents tree's key */

uint32_t oofs_len_blocks(const struct oofs *v, uint32_t length)
{
    uint8_t bs = v->hdr.block_shift;

    return (length >> bs) + ((length & ((1UL << bs) - 1)) != 0);
}

void oofs_xc_forget(struct oofs *v)
{
    v->xc.valid = 0;
    v->xsec_lba = 0;
}

/* ---- The extents tree, a sector at a time ---- */

/* n bytes at offset off of the extents tree's node k into dst. */
static int xs_get(struct oofs *v, uint32_t k, uint16_t off, uint8_t *dst, uint16_t n)
{
    uint32_t lba, run;
    uint16_t at, take;
    int err;

    while (n) {
        err = oofs_node_lba(v, &v->ext, k, (uint32_t)off >> OOFS_SECTOR_SHIFT, &lba, &run);
        if (err)
            return err;
        if (lba != v->xsec_lba) {
            v->xsec_lba = 0;
            err = oofs_read_sectors(v, lba, 1, v->xsec);
            if (err)
                return err;
            v->xsec_lba = lba;
        }
        at = (uint16_t)(off & (OOFS_SECTOR - 1));
        take = (uint16_t)(OOFS_SECTOR - at);
        if (take > n)
            take = n;
        memcpy(dst, v->xsec + at, take);
        dst += take;
        off = (uint16_t)(off + take);
        n = (uint16_t)(n - take);
    }
    return OOFS_OK;
}

/* Node k's descriptor, for height h: its count and prev link. */
static int xs_node(struct oofs *v, uint32_t k, uint16_t h, uint16_t *count, uint32_t *prev)
{
    uint8_t d[12];
    int err;

    if (k == 0 || k >= v->ext.nodes)
        return OOFS_ECORRUPT;
    err = xs_get(v, k, 0, d, sizeof d);
    if (err)
        return err;
    *count = oofs_get16le(d + 10);
    *prev = oofs_get32le(d + 4);
    if (d[8] != (h == 1 ? OOFS_NK_LEAF : OOFS_NK_INDEX) || d[9] != h || *count == 0
        || 2UL * (*count + 1) > (uint32_t)OOFS_NSIZE(v) - OOFS_ND_DESC)
        return OOFS_ECORRUPT;
    return OOFS_OK;
}

/* Record i's offset in node k, inside the records' space for records of rs bytes. */
static int xs_off(struct oofs *v, uint32_t k, uint16_t count, uint16_t i, uint16_t rs, uint16_t *off)
{
    uint16_t N = OOFS_NSIZE(v);
    uint8_t b[2];
    int err = xs_get(v, k, (uint16_t)(N - 2 - 2 * i), b, 2);

    if (err)
        return err;
    *off = oofs_get16le(b);
    if (*off < OOFS_ND_DESC || (*off & 1) || (uint32_t)*off + rs > (uint32_t)N - 2UL * (count + 1))
        return OOFS_ECORRUPT;
    return OOFS_OK;
}

/* The number of records of node k whose keys are <= key. */
static int xs_below(struct oofs *v, uint32_t k, uint16_t count, uint16_t rs, const uint8_t *key, uint16_t *n)
{
    uint16_t lo = 0, hi = count, mid, off;
    uint8_t rk[XKEY];
    int err;

    while (lo < hi) {
        mid = (uint16_t)((lo + hi) / 2);
        err = xs_off(v, k, count, mid, rs, &off);
        if (!err)
            err = xs_get(v, k, off, rk, XKEY);
        if (err)
            return err;
        if (oofs_key_cmp(&v->ext, rk, key) <= 0)
            lo = (uint16_t)(mid + 1);
        else
            hi = mid;
    }
    *n = lo;
    return OOFS_OK;
}

int oofs_ext_floor(struct oofs *v, uint32_t id, uint8_t fork, uint32_t pos, uint32_t *rpos, struct oofs_extent *e)
{
    uint8_t key[XKEY], rk[XKEY + 8];
    uint16_t h, count, n, off, i;
    uint32_t k = v->ext.root, prev;
    int err;

    if (!k)
        return OOFS_ENOENT;
    if (v->ext.depth == 0 || v->ext.depth > OOFS_MAX_DEPTH)
        return OOFS_ECORRUPT;
    oofs_put32le(key, id);
    key[4] = fork;
    key[5] = 0;
    oofs_put32le(key + 6, pos);
    for (h = v->ext.depth; h > 1; h--) {
        err = xs_node(v, k, h, &count, &prev);
        if (!err)
            err = xs_below(v, k, count, 14, key, &n);
        if (!err)
            err = xs_off(v, k, count, n ? (uint16_t)(n - 1) : 0, 14, &off);
        if (!err)
            err = xs_get(v, k, (uint16_t)(off + XKEY), rk, 4);
        if (err)
            return err;
        k = oofs_get32le(rk);
    }
    err = xs_node(v, k, 1, &count, &prev);
    if (!err)
        err = xs_below(v, k, count, OOFS_EXT_REC, key, &n);
    if (err)
        return err;
    if (n == 0) {
        /* under this leaf's first key: the floor is the previous leaf's last record */
        if (!prev)
            return OOFS_ENOENT;
        k = prev;
        err = xs_node(v, k, 1, &count, &prev);
        if (err)
            return err;
        n = count;
    }
    err = xs_off(v, k, count, (uint16_t)(n - 1), OOFS_EXT_REC, &off);
    if (!err)
        err = xs_get(v, k, off, rk, XKEY);
    if (err)
        return err;
    if (oofs_key_cmp(&v->ext, rk, key) > 0)
        return OOFS_ECORRUPT;
    if (oofs_get32le(rk) != id || rk[4] != fork)
        return OOFS_ENOENT;
    *rpos = oofs_get32le(rk + 6);
    for (i = 0; i < OOFS_HDR_EXTENTS; i++) {
        err = xs_get(v, k, (uint16_t)(off + XKEY + 8 * i), rk, 8);
        if (err)
            return err;
        e[i].start = oofs_get32le(rk);
        e[i].count = oofs_get32le(rk + 4);
    }
    return OOFS_OK;
}

/* ---- Finding a stream's blocks ---- */

/* v->xc: the overflow record of s with the greatest position <= b, its extents' blocks summed. rb is what the
 * record's own extents cover: an overflow record starts at or after it. */
static int xc_load(struct oofs *v, const struct oofs_stream *s, uint32_t b, uint32_t rb)
{
    struct oofs_xcache *c = &v->xc;
    uint32_t sum = 0;
    int i, err;

    if (c->valid && c->id == s->id && c->fork == s->fork && b >= c->pos && b - c->pos < c->blocks)
        return OOFS_OK;
    c->valid = 0;
    err = oofs_ext_floor(v, s->id, s->fork, b, &c->pos, c->e);
    if (err)
        return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
    for (i = 0; i < OOFS_HDR_EXTENTS && c->e[i].count; i++) {
        if (sum + c->e[i].count < sum)
            return OOFS_ECORRUPT;
        sum += c->e[i].count;
    }
    if (c->pos < rb || sum == 0)
        return OOFS_ECORRUPT;
    c->id = s->id;
    c->fork = s->fork;
    c->blocks = sum;
    c->valid = 1;
    return OOFS_OK;
}

int oofs_stream_map(struct oofs *v, const struct oofs_stream *s, uint32_t b, uint32_t *blk, uint32_t *run)
{
    const struct oofs_extent *e = s->slot;
    uint32_t base = 0;
    int i, n = s->nslots, err;

    if (b >= s->blocks)
        return OOFS_ECORRUPT;
    for (i = 0; i < n && e[i].count; i++) {
        if (b - base < e[i].count)
            goto found;
        base += e[i].count;
    }
    if (i < n || s->id == OOFS_ID_EXTENTS)
        return OOFS_ECORRUPT;           /* the extents tree has only the header's 8 */
    err = xc_load(v, s, b, base);
    if (err)
        return err;
    e = v->xc.e;
    base = v->xc.pos;
    for (i = 0; i < OOFS_HDR_EXTENTS && e[i].count; i++) {
        if (b - base < e[i].count)
            goto found;
        base += e[i].count;
    }
    return OOFS_ECORRUPT;
found:
    if (e[i].start >= v->hdr.total_blocks || e[i].count > v->hdr.total_blocks - e[i].start)
        return OOFS_ECORRUPT;
    *blk = e[i].start + (b - base);
    *run = e[i].count - (b - base);
    if (*run > s->blocks - b)
        *run = s->blocks - b;
    return OOFS_OK;
}

/* ---- Growing and shrinking ---- */

/* Where a stream ends: what its record's extents cover (rb), its last used slot there (-1 none), and whether its
 * last extent is in an overflow record (then in v->xc, its last used slot xslot); end, the block after its last,
 * 0 when it has none. */
struct tail {
    uint32_t rb, end;
    int slot, xslot;
    uint8_t over;
};

static int tail(struct oofs *v, const struct oofs_stream *s, struct tail *t)
{
    struct oofs_xcache *c = &v->xc;
    uint32_t sum = 0;
    int i, err;

    t->rb = 0;
    t->end = 0;
    t->slot = t->xslot = -1;
    t->over = 0;
    for (i = 0; i < s->nslots && s->slot[i].count; i++) {
        t->rb += s->slot[i].count;
        t->slot = i;
    }
    if (t->slot >= 0)
        t->end = s->slot[t->slot].start + s->slot[t->slot].count;
    if (s->blocks == t->rb)
        return OOFS_OK;
    if (i < s->nslots || s->blocks < t->rb || s->id == OOFS_ID_EXTENTS)
        return OOFS_ECORRUPT;
    if (!(c->valid && c->id == s->id && c->fork == s->fork && c->pos + c->blocks == s->blocks)) {
        c->valid = 0;
        err = oofs_ext_floor(v, s->id, s->fork, OOFS_POS_LAST, &c->pos, c->e);
        if (err)
            return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
        for (i = 0; i < OOFS_HDR_EXTENTS && c->e[i].count; i++)
            sum += c->e[i].count;
        if (c->pos < t->rb || sum == 0 || c->pos + sum != s->blocks)
            return OOFS_ECORRUPT;
        c->id = s->id;
        c->fork = s->fork;
        c->blocks = sum;
        c->valid = 1;
    }
    for (i = 0; i < OOFS_HDR_EXTENTS && c->e[i].count; i++)
        t->xslot = i;
    t->end = c->e[t->xslot].start + c->e[t->xslot].count;
    t->over = 1;
    return OOFS_OK;
}

/* v->xrec: the key (id, fork, pos), and the extents e (8), or none. */
static void xrec_build(struct oofs *v, uint32_t id, uint8_t fork, uint32_t pos, const struct oofs_extent *e)
{
    int i;

    memset(v->xrec, 0, OOFS_EXT_REC);
    oofs_put32le(v->xrec, id);
    v->xrec[4] = fork;
    oofs_put32le(v->xrec + 6, pos);
    for (i = 0; e && i < OOFS_HDR_EXTENTS; i++) {
        oofs_put32le(v->xrec + XKEY + 8 * i, e[i].start);
        oofs_put32le(v->xrec + XKEY + 8 * i + 4, e[i].count);
    }
}

int oofs_stream_add(struct oofs *v, struct oofs_stream *s, uint32_t start, uint32_t count)
{
    struct oofs_xcache *c = &v->xc;
    struct tail t;
    int err = tail(v, s, &t);

    if (err)
        return err;
    if (!t.over) {
        if (t.slot >= 0 && t.end == start) {
            s->slot[t.slot].count += count;
        } else if (t.slot + 1 < s->nslots) {
            s->slot[t.slot + 1].start = start;
            s->slot[t.slot + 1].count = count;
        } else if (s->id == OOFS_ID_EXTENTS) {
            return OOFS_ENOSPC;         /* its 8 are all it has */
        } else {
            xrec_build(v, s->id, s->fork, t.rb, 0);
            oofs_put32le(v->xrec + XKEY, start);
            oofs_put32le(v->xrec + XKEY + 4, count);
            err = oofs_bt_insert(v, &v->ext, v->xrec, OOFS_EXT_REC);
        }
    } else if (t.end != start && t.xslot + 1 == OOFS_HDR_EXTENTS) {
        xrec_build(v, s->id, s->fork, c->pos + c->blocks, 0);
        oofs_put32le(v->xrec + XKEY, start);
        oofs_put32le(v->xrec + XKEY + 4, count);
        err = oofs_bt_insert(v, &v->ext, v->xrec, OOFS_EXT_REC);
    } else {
        if (t.end == start) {
            c->e[t.xslot].count += count;
        } else {
            c->e[t.xslot + 1].start = start;
            c->e[t.xslot + 1].count = count;
        }
        xrec_build(v, s->id, s->fork, c->pos, c->e);
        err = oofs_bt_replace(v, &v->ext, v->xrec, OOFS_EXT_REC);
    }
    if (!err)
        s->blocks += count;
    return err;
}

/* Up to want blocks from the bitmap, starting at hint if it is free, else a run of want anywhere from there, else
 * whatever run comes first. */
static int take(struct oofs *v, uint32_t hint, uint32_t want, uint32_t *start, uint32_t *got)
{
    uint8_t used = 1;
    int err;

    if (hint && hint < v->hdr.total_blocks && oofs_bm_get(v, hint, &used) == OOFS_OK && !used)
        return oofs_bm_alloc(v, hint, 1, want, start, got);
    err = oofs_bm_alloc(v, hint, want, want, start, got);
    if (err == OOFS_ENOSPC && want > 1)
        err = oofs_bm_alloc(v, hint, 1, want, start, got);
    return err;
}

int oofs_stream_grow(struct oofs *v, struct oofs_stream *s, uint32_t nb)
{
    struct tail t;
    uint32_t start, got;
    int err;

    while (s->blocks < nb) {
        err = tail(v, s, &t);
        if (err)
            return err;
        if (s->id != OOFS_ID_EXTENTS && (t.over || t.slot + 1 >= s->nslots)) {
            /* an overflow record may change: the extents tree's room first, so that its own growth isn't taken
             * from between the stream's blocks */
            err = oofs_tree_reserve(v, &v->ext, (uint32_t)v->ext.depth + 1);
            if (!err)
                err = tail(v, s, &t);
            if (err)
                return err;
        }
        if (v->freed) {
            /* blocks freed by a transaction not yet durable may be among those taken: that transaction is
             * made durable before a stream's bytes are written over them (log.c) */
            err = oofs_barrier(v);
            if (err)
                return err;
        }
        err = take(v, t.end ? t.end : v->bm_hint, nb - s->blocks, &start, &got);
        if (err)
            return err;
        v->fresh = 1;               /* its bytes reach the disk before the transaction (log.c) */
        err = oofs_stream_add(v, s, start, got);
        if (err) {
            oofs_bm_free(v, start, got);
            return err;
        }
    }
    return OOFS_OK;
}

/* Free the part of e (covering stream blocks from base) at or past stream block nb; e is cut to match. */
static int cut(struct oofs *v, struct oofs_extent *e, int n, uint32_t base, uint32_t nb)
{
    uint32_t c;
    int i, err;

    for (i = 0; i < n && e[i].count; i++) {
        c = e[i].count;
        if (base >= nb) {
            err = oofs_bm_free(v, e[i].start, c);
            e[i].start = e[i].count = 0;
        } else if (c > nb - base) {
            err = oofs_bm_free(v, e[i].start + (nb - base), c - (nb - base));
            e[i].count = nb - base;
        } else {
            err = OOFS_OK;
        }
        if (err)
            return err;
        base += c;
    }
    return OOFS_OK;
}

int oofs_stream_trim(struct oofs *v, struct oofs_stream *s, uint32_t nb)
{
    struct oofs_xcache *c = &v->xc;
    struct tail t;
    int err;

    if (nb >= s->blocks)
        return OOFS_OK;
    for (;;) {
        err = tail(v, s, &t);
        if (err)
            return err;
        if (!t.over)
            break;
        err = cut(v, c->e, OOFS_HDR_EXTENTS, c->pos, nb);
        if (err)
            return err;
        if (c->pos >= nb) {
            /* the whole record goes */
            xrec_build(v, s->id, s->fork, c->pos, 0);
            s->blocks = c->pos;
            err = oofs_bt_delete(v, &v->ext, v->xrec);
            if (err)
                return err;
            continue;
        }
        xrec_build(v, s->id, s->fork, c->pos, c->e);
        s->blocks = nb;
        return oofs_bt_replace(v, &v->ext, v->xrec, OOFS_EXT_REC);
    }
    err = cut(v, s->slot, s->nslots, 0, nb);
    if (!err)
        s->blocks = nb;
    return err;
}

/* ---- A stream's bytes ---- */

static int stream_io(struct oofs *v, const struct oofs_stream *s, uint32_t pos, uint32_t n, uint8_t *buf,
                     uint8_t mode, uint32_t limit)
{
    uint8_t bs = v->hdr.block_shift, ss = (uint8_t)(bs - OOFS_SECTOR_SHIFT);
    uint32_t blk, run, lba, secs, adv, at, sp, lim;
    int err;

    while (n) {
        err = oofs_stream_map(v, s, pos >> bs, &blk, &run);
        if (err)
            return err;
        at = pos & ((1UL << bs) - 1);
        lba = (blk << ss) + (at >> OOFS_SECTOR_SHIFT);
        secs = (run << ss) - (at >> OOFS_SECTOR_SHIFT);
        at = pos & (OOFS_SECTOR - 1);
        if (at || n < OOFS_SECTOR) {
            /* a sector in part, through v->sec */
            adv = OOFS_SECTOR - at;
            if (adv > n)
                adv = n;
            err = oofs_read_sectors(v, lba, 1, v->sec);
            if (err)
                return err;
            if (mode == OOFS_IO_READ) {
                memcpy(buf, v->sec + at, adv);
            } else {
                if (mode == OOFS_IO_WRITE)
                    memcpy(v->sec + at, buf, adv);
                else
                    memset(v->sec + at, 0, adv);
                sp = pos - at;                  /* the sector's first byte in the stream */
                lim = limit - sp;
                if (limit >= sp && lim < OOFS_SECTOR && lim >= at + adv)
                    memset(v->sec + lim, 0, OOFS_SECTOR - lim);
                err = oofs_write_sectors(v, lba, 1, v->sec);
                if (err)
                    return err;
            }
        } else {
            /* whole sectors, as many as the extent holds */
            if (secs > n >> OOFS_SECTOR_SHIFT)
                secs = n >> OOFS_SECTOR_SHIFT;
            if (mode == OOFS_IO_READ)
                err = oofs_read_sectors(v, lba, secs, buf);
            else if (mode == OOFS_IO_WRITE)
                err = oofs_write_sectors(v, lba, secs, buf);
            else
                err = oofs_zero_sectors(v, lba, secs);
            if (err)
                return err;
            adv = secs << OOFS_SECTOR_SHIFT;
        }
        pos += adv;
        n -= adv;
        if (mode != OOFS_IO_ZERO)
            buf += adv;
    }
    return OOFS_OK;
}

/* A stream's bytes go to their place, never to the intent log (log.c): v->direct while they are written. */
int oofs_stream_io(struct oofs *v, const struct oofs_stream *s, uint32_t pos, uint32_t n, uint8_t *buf,
                   uint8_t mode, uint32_t limit)
{
    uint8_t was = v->direct;
    int err;

    v->direct = 1;
    err = stream_io(v, s, pos, n, buf, mode, limit);
    v->direct = was;
    return err;
}
