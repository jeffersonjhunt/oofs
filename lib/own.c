/* own.c: fsck's streams, overflow records and bitmap (spec/format.md, "Extents and streams", "The allocation
 * bitmap", "The extents overflow tree").
 *
 * A stream: its record's (or the header's) extents, used ones first, each inside the volume; then, when they are
 * all used and its length needs more, its overflow records in order, each found by its key (id, fork, position),
 * each position the last's plus its blocks, only the last with unused slots; and its blocks exactly ceil(length /
 * B), so no extent lies past the length beyond a block's rounding.
 *
 * The overflow records: each one's form, and its owner: the catalog (ID 2) or a file's or folder's record whose
 * stream reaches the record's position from past its record's extents. A record no stream owns is an orphan;
 * repair deletes it. Records owned but on no stream's chain are counted and reported.
 *
 * The bitmap: every block's owners marked in a map, a window at a time (v->chk_map, or the second node buffer):
 * the boot area and header, the last block, the bitmap, the log, both trees (the catalog's overflow extents too)
 * and every stream, from the catalog's leaves along their chains. A block marked twice is owned twice: reported,
 * never repaired. Then the bitmap is compared with the map: a 1 that nothing owns, or a 0 that something does, is
 * an error, or with repair (when the trees and streams were found sound, so that what owns a block is known) set
 * right. Bits past the volume's last block are cleared. */
#include <string.h>
#include "oofs_int.h"

#define SHOW 8                  /* blocks named a finding before they are only counted */

/* The window of the ownership map being marked. */
struct own {
    struct oofs_chk *c;
    uint8_t *map;
    uint32_t base, bits, doubles;
};

static int extent_ok(const struct oofs *v, const struct oofs_extent *e)
{
    return e->start < v->hdr.total_blocks && e->count <= v->hdr.total_blocks - e->start;
}

/* Mark blocks start to start + count - 1 (inside the volume) in o's window: a block marked already is owned
 * twice. */
static void own_mark(struct own *o, uint32_t start, uint32_t count)
{
    uint32_t s, e, b;
    uint8_t m;

    if (start >= o->base) {
        s = start - o->base;
        if (s >= o->bits)
            return;
    } else {
        if (count <= o->base - start)
            return;
        s = 0;
    }
    e = start + count - o->base;
    if (e > o->bits)
        e = o->bits;
    for (b = s; b < e; b++) {
        m = (uint8_t)(1u << (b & 7));
        if (o->map[b >> 3] & m) {
            if (++o->doubles <= SHOW)
                oofs_chk_error(o->c, "block %lu is owned twice", o->base + b, 0);
        } else {
            o->map[b >> 3] |= m;
        }
    }
}

/* ---- A stream ---- */

/* A list of n extents: its form reported (unless o), each good one marked (if o); the blocks they hold in *sum,
 * whether an unused slot was met in *ended. */
static void slots(struct oofs_chk *c, struct own *o, uint32_t id, uint8_t fork, const struct oofs_extent *e, int n,
                  uint32_t *sum, uint8_t *ended)
{
    int i;

    *sum = 0;
    *ended = 0;
    for (i = 0; i < n; i++) {
        if (!e[i].count) {
            if (e[i].start && !o)
                oofs_chk_error(c, "ID %lu, stream %lu: an unused extent slot isn't zero", id, fork);
            *ended = 1;
            continue;
        }
        if (*ended && !o)
            oofs_chk_error(c, "ID %lu, stream %lu: a used extent follows an unused one", id, fork);
        if (!extent_ok(c->v, &e[i])) {
            if (!o)
                oofs_chk_error(c, "ID %lu, stream %lu: an extent passes the volume's end", id, fork);
            continue;
        }
        if (o)
            own_mark(o, e[i].start, e[i].count);
        if (*sum + e[i].count < *sum)
            *sum = 0xFFFFFFFFUL;
        else
            *sum += e[i].count;
    }
}

static OOFS_NOINLINE void stream_walk(struct oofs_chk *c, struct own *o, uint32_t id, uint8_t fork,
                                      const struct oofs_extent *e, uint8_t n, uint32_t length)
{
    struct oofs *v = c->v;
    struct oofs_extent x[OOFS_HDR_EXTENTS];
    uint32_t nb = oofs_len_blocks(v, length), have, pos, rpos, sum, steps = 0;
    uint8_t ended, xended;
    int err;

    slots(c, o, id, fork, e, n, &have, &ended);
    pos = have;
    while (!ended && have < nb) {
        if (++steps > v->ext.records + 1)
            break;
        err = oofs_ext_floor(v, id, fork, pos, &rpos, x);
        if (err || rpos != pos) {
            if (!o)
                oofs_chk_error(c, err == OOFS_ECORRUPT || err == OOFS_EIO
                               ? "ID %lu, stream %lu: its overflow records can't be read"
                               : "ID %lu, stream %lu: an overflow record is missing", id, fork);
            break;
        }
        if (!o)
            c->claimed++;
        slots(c, o, id, fork, x, OOFS_HDR_EXTENTS, &sum, &xended);
        if (!sum) {
            if (!o)
                oofs_chk_error(c, "ID %lu, stream %lu: an overflow record holds no extent", id, fork);
            break;
        }
        have = have + sum < have ? 0xFFFFFFFFUL : have + sum;
        pos = have;
        if (xended && have < nb && !o)
            oofs_chk_error(c, "ID %lu, stream %lu: an overflow record before its last has unused slots", id,
                           fork);
    }
    if (have != nb && !o)
        oofs_chk_error(c, "ID %lu, stream %lu: its extents' blocks don't match its length", id, fork);
}

void oofs_chk_stream(struct oofs_chk *c, uint32_t id, uint8_t fork, const struct oofs_extent *e, uint8_t n,
                     uint32_t length)
{
    stream_walk(c, 0, id, fork, e, n, length);
}

/* ---- The overflow records ---- */

/* An extents tree record r: 1 if no stream owns it (its catalog record gone, or its stream doesn't reach it), 0
 * if one does or it can't be told (the catalog damaged: that is reported there). */
static OOFS_NOINLINE int orphan(struct oofs_chk *c, const uint8_t *r)
{
    struct oofs *v = c->v;
    uint32_t id = oofs_get32le(r), pos = oofs_get32le(r + 6), rb = 0, len, i;
    uint8_t fork = r[4], n, *cr, *d;
    const struct oofs_extent *h = v->hdr.catalog_extents;
    int err;

    if (r[5] || fork > OOFS_FORK_ATTR)
        return 1;
    if (id == OOFS_ID_CATALOG) {
        for (i = 0; i < OOFS_HDR_EXTENTS; i++)
            rb += h[i].count;
        return fork || !h[OOFS_HDR_EXTENTS - 1].count || pos < rb
            || pos >= v->hdr.catalog_length >> v->hdr.block_shift;
    }
    if (id < OOFS_FIRST_ID && id != OOFS_ID_ROOT)
        return 1;                       /* the root's attribute stream may overflow too */
    err = oofs_cat_find(v, id, &cr, &d);
    if (err)
        return err == OOFS_ENOENT;
    if (fork == OOFS_FORK_DATA && oofs_get16le(d) != OOFS_KIND_FILE)
        return 1;
    len = oofs_get32le(d + (fork ? 28 : 72));
    d += fork ? 32 : 76;
    n = fork ? 1 : 3;
    for (i = 0; i < n; i++) {
        if (!oofs_get32le(d + 8 * i + 4))
            return 1;               /* the record's slots aren't all used: it has no overflow */
        rb += oofs_get32le(d + 8 * i + 4);
    }
    return pos < rb || pos >= oofs_len_blocks(v, len);
}

/* The extents tree's leaves from first_leaf, each record's form and owner. With del, the first orphan's key is
 * left in v->xrec and 1 returned; else each orphan is reported. 0 at the end. */
static OOFS_NOINLINE int scan(struct oofs_chk *c, uint8_t del, uint32_t *records, uint32_t *orphans)
{
    struct oofs *v = c->v;
    uint16_t N = OOFS_NSIZE(v), i, n;
    uint32_t k = v->ext.first_leaf, steps = 0;
    uint8_t *r;

    while (k && ++steps <= v->ext.nodes) {
        if (oofs_bt_read(v, &v->ext, k, v->node2, 1))
            return 0;                   /* the walk reported it */
        n = oofs_nd_count(v->node2);
        for (i = 0; i < n; i++) {
            r = oofs_nd_rec(v->node2, N, i);
            if (!orphan(c, r)) {
                (*records)++;
                continue;
            }
            if (del) {
                memcpy(v->xrec, r, OOFS_EXT_REC);
                return 1;
            }
            (*orphans)++;
            oofs_chk_error(c, "the overflow record for ID %lu at block %lu belongs to no stream", oofs_get32le(r),
                           oofs_get32le(r + 6));
        }
        k = oofs_get32le(v->node2);
    }
    return 0;
}

int oofs_chk_overflow(struct oofs_chk *c, uint8_t trusted)
{
    struct oofs *v = c->v;
    uint32_t records = 0, orphans = 0, gone = 0, dummy = 0;
    uint8_t was = v->mounted;
    int err = OOFS_OK;

    if (!v->ext.root)
        return OOFS_OK;
    if (c->repair && trusted) {
        /* orphans deleted, one at a time from the start; the volume is opened for writing meanwhile */
        v->mounted = 2;
        v->bm_lba = 0;
        v->bm_dirty = 0;
        while (gone <= v->ext.records && scan(c, 1, &dummy, &orphans)) {
            oofs_chk_fixed(c, "the overflow record for ID %lu at block %lu belonged to no stream: deleted",
                           oofs_get32le(v->xrec), oofs_get32le(v->xrec + 6));
            err = oofs_bt_delete(v, &v->ext, v->xrec);
            if (err)
                break;
            gone++;
            dummy = 0;
        }
        if (!err)
            err = oofs_bm_flush(v);
        if (!err)
            err = oofs_tree_flush(v, &v->ext);
        v->mounted = was;
        if (err)
            return err;
        orphans = 0;
    }
    scan(c, 0, &records, &orphans);
    if (records > c->claimed)
        oofs_chk_error(c, "%lu overflow records have an owner but are on no stream's chain", records - c->claimed,
                       0);
    return OOFS_OK;
}

/* ---- Folders' entries, mended ---- */

int oofs_chk_mend_entries(struct oofs_chk *c)
{
    struct oofs *v = c->v;
    uint16_t N = OOFS_NSIZE(v), i, n, K, len;
    uint32_t k = v->cat.first_leaf, steps = 0, id, count, more;
    uint8_t *r, *d, *x, dirty;
    int err;

    while (k && ++steps <= v->cat.nodes) {
        err = oofs_bt_read(v, &v->cat, k, v->node, 1);
        if (err)
            return err;
        n = oofs_nd_count(v->node);
        dirty = 0;
        for (i = 0; i < n; i++) {
            r = oofs_nd_rec(v->node, N, i);
            K = oofs_key_size(&v->cat, r);
            d = r + K;
            if (oofs_get16le(d) != OOFS_KIND_FOLDER || oofs_nd_len(v->node, N, i) < K + 80)
                continue;
            id = oofs_get32le(d + 4);
            count = 0;
            oofs_put32le(v->key, id);
            v->key[4] = v->key[5] = 0;
            for (more = 0; more <= v->cat.records; more++) {
                if (oofs_bt_next(v, &v->cat, v->key, v->node2, &x, &len) || oofs_get32le(x) != id || !x[4])
                    break;
                count++;
                memcpy(v->key, x, oofs_key_size(&v->cat, x));
            }
            if (oofs_get32le(d + 72) != count) {
                oofs_chk_fixed(c, "folder %lu's entries set to %lu", id, count);
                oofs_put32le(d + 72, count);
                dirty = 1;
            }
        }
        if (dirty) {
            err = oofs_node_write(v, &v->cat, k, v->node);
            if (err)
                return err;
        }
        k = oofs_get32le(v->node);
    }
    return OOFS_OK;
}

/* ---- The bitmap ---- */

static OOFS_NOINLINE void own_record(struct oofs_chk *c, struct own *o, const uint8_t *r, uint16_t len)
{
    struct oofs_extent e[3];
    uint16_t K = oofs_key_size(&c->v->cat, r), kind = oofs_get16le(r + K), i;
    const uint8_t *d = r + K;
    uint32_t id;

    if ((kind != OOFS_KIND_FILE && kind != OOFS_KIND_FOLDER) || len < K + 100)
        return;
    id = oofs_get32le(d + 4);
    e[0].start = oofs_get32le(d + 32);
    e[0].count = oofs_get32le(d + 36);
    stream_walk(c, o, id, OOFS_FORK_ATTR, e, 1, oofs_get32le(d + 28));
    if (kind != OOFS_KIND_FILE)
        return;
    for (i = 0; i < 3; i++) {
        e[i].start = oofs_get32le(d + 76 + 8 * i);
        e[i].count = oofs_get32le(d + 80 + 8 * i);
    }
    stream_walk(c, o, id, OOFS_FORK_DATA, e, 3, oofs_get32le(d + 72));
}

/* Every owner, marked in the window. */
static OOFS_NOINLINE void own_all(struct own *o)
{
    struct oofs *v = o->c->v;
    struct oofs_hdr *h = &v->hdr;
    uint16_t N = OOFS_NSIZE(v), i, n;
    uint32_t k, steps = 0;

    own_mark(o, 0, oofs_head_blocks(h->block_shift));
    own_mark(o, h->total_blocks - 1, 1);
    own_mark(o, h->bitmap_start, h->bitmap_blocks);
    if (h->log_blocks)
        own_mark(o, h->log_start, h->log_blocks);
    for (i = 0; i < OOFS_HDR_EXTENTS; i++)
        if (h->extents_extents[i].count)
            own_mark(o, h->extents_extents[i].start, h->extents_extents[i].count);
    stream_walk(o->c, o, OOFS_ID_CATALOG, 0, h->catalog_extents, OOFS_HDR_EXTENTS, h->catalog_length);
    for (k = v->cat.first_leaf; k && ++steps <= v->cat.nodes; k = oofs_get32le(v->node)) {
        if (oofs_bt_read(v, &v->cat, k, v->node, 1))
            return;
        n = oofs_nd_count(v->node);
        for (i = 0; i < n; i++)
            own_record(o->c, o, oofs_nd_rec(v->node, N, i), oofs_nd_len(v->node, N, i));
    }
}

struct cmp {
    uint32_t lba, stray, lost, past, zeros;
    uint8_t dirty, fix;
};

/* Bitmap bit b (block b's) against owned: counted, and set right if fixing. Past the volume's last block, a bit
 * must be 0. */
static int compare(struct oofs_chk *c, struct cmp *m, uint32_t b, uint8_t owned)
{
    struct oofs *v = c->v;
    uint8_t ss = v->hdr.block_shift - OOFS_SECTOR_SHIFT, *p, bit;
    uint32_t lba = (v->hdr.bitmap_start << ss) + b / (OOFS_SECTOR * 8UL);
    int err;

    if (lba != m->lba) {
        if (m->dirty) {
            err = oofs_write_sectors(v, m->lba, 1, v->sec);
            if (err)
                return err;
            m->dirty = 0;
        }
        m->lba = 0;
        err = oofs_read_sectors(v, lba, 1, v->sec);
        if (err)
            return err;
        m->lba = lba;
    }
    p = v->sec + (b % (OOFS_SECTOR * 8UL)) / 8;
    bit = (uint8_t)((*p >> (b & 7)) & 1);
    if (b >= v->hdr.total_blocks) {
        if (bit) {
            m->past++;
            if (m->fix) {
                *p ^= (uint8_t)(1u << (b & 7));
                m->dirty = 1;
            }
        }
        return OOFS_OK;
    }
    if (bit != owned) {
        if (bit && ++m->stray <= SHOW && !m->fix)
            oofs_chk_error(c, "block %lu is in use in the bitmap, but nothing owns it", b, 0);
        else if (!bit && ++m->lost <= SHOW && !m->fix)
            oofs_chk_error(c, "block %lu is free in the bitmap, but something owns it", b, 0);
        if (m->fix) {
            *p ^= (uint8_t)(1u << (b & 7));
            m->dirty = 1;
            bit = owned;
        }
    }
    if (!bit)
        m->zeros++;
    return OOFS_OK;
}

int oofs_chk_bitmap(struct oofs_chk *c, uint8_t trusted, uint32_t *zeros)
{
    struct oofs *v = c->v;
    struct own o;
    struct cmp m;
    uint32_t total = v->hdr.total_blocks, bytes, b, end, extra, i;
    int err;

    memset(&o, 0, sizeof o);
    memset(&m, 0, sizeof m);
    o.c = c;
    o.map = v->chk_map ? v->chk_map : v->node2;
    bytes = v->chk_map ? v->chk_map_size : v->node_size;
    if (bytes < OOFS_SECTOR || !o.map)
        return OOFS_EINVAL;
    o.bits = bytes * 8;
    m.fix = c->repair && trusted;
    for (o.base = 0; o.base < total; o.base += o.bits) {
        memset(o.map, 0, bytes);
        own_all(&o);
        end = total - o.base < o.bits ? total : o.base + o.bits;
        for (b = o.base; b < end; b++) {
            err = compare(c, &m, b, (uint8_t)((o.map[(b - o.base) >> 3] >> ((b - o.base) & 7)) & 1));
            if (err)
                return err;
        }
        if (o.bits >= total - o.base)
            break;
    }
    /* the bits past the volume's last block, to the bitmap's end (the count is right modulo 2^32) */
    extra = (v->hdr.bitmap_blocks << (v->hdr.block_shift + 3)) - total;
    for (i = 0; i < extra; i++) {
        err = compare(c, &m, total + i, 0);
        if (err)
            return err;
    }
    if (m.dirty) {
        err = oofs_write_sectors(v, m.lba, 1, v->sec);
        if (err)
            return err;
    }
    if (o.doubles > SHOW)
        oofs_chk_error(c, "... %lu blocks in all owned twice", o.doubles, 0);
    if (m.fix) {
        if (m.stray)
            oofs_chk_fixed(c, "%lu blocks in use in the bitmap that nothing owned were freed", m.stray, 0);
        if (m.lost)
            oofs_chk_fixed(c, "%lu blocks free in the bitmap that something owns were marked in use", m.lost, 0);
        if (m.past)
            oofs_chk_fixed(c, "%lu bits past the volume's last block were cleared", m.past, 0);
    } else {
        if (m.stray > SHOW)
            oofs_chk_error(c, "... %lu blocks in all in use that nothing owns", m.stray, 0);
        if (m.lost > SHOW)
            oofs_chk_error(c, "... %lu blocks in all free that something owns", m.lost, 0);
        if (m.past)
            oofs_chk_error(c, "%lu bits past the volume's last block are set in the bitmap", m.past, 0);
    }
    *zeros = m.zeros;
    return OOFS_OK;
}
