/* node.c: B-tree nodes (spec/format.md, "B-tree nodes"): a node's layout in a buffer, a node read and written
 * through its tree's extents, the tree's header record, the node map and its map nodes, and growing a tree.
 *
 * The header record and the map bits are changed a sector at a time through v->sec, so that neither needs a node
 * buffer: the header record is in node 0's first sector, and a map bit's sector is found from the node's number.
 *
 * A tree is a stream (stream.c): its nodes are found through the header's 8 extents and, for the catalog, its
 * overflow records in the extents tree (ID 2), which are read a sector at a time without a node buffer. */
#include <string.h>
#include "oofs_int.h"

/* ---- A node in a buffer ---- */

static void set_off(uint8_t *b, uint16_t N, uint16_t i, uint16_t off)
{
    oofs_put16le(b + N - 2 - 2 * (uint32_t)i, off);
}

uint16_t oofs_nd_count(const uint8_t *b)
{
    return oofs_get16le(b + 10);
}

uint16_t oofs_nd_off(const uint8_t *b, uint16_t N, uint16_t i)
{
    return oofs_get16le(b + (uint16_t)(N - 2 - 2 * i));
}

uint16_t oofs_nd_len(const uint8_t *b, uint16_t N, uint16_t i)
{
    return (uint16_t)(oofs_nd_off(b, N, (uint16_t)(i + 1)) - oofs_nd_off(b, N, i));
}

uint8_t *oofs_nd_rec(uint8_t *b, uint16_t N, uint16_t i)
{
    return b + oofs_nd_off(b, N, i);
}

uint16_t oofs_nd_used(const uint8_t *b, uint16_t N)
{
    uint16_t n = oofs_nd_count(b);
    return (uint16_t)(oofs_nd_off(b, N, n) - OOFS_ND_DESC + 2 * n);
}

uint16_t oofs_nd_room(const uint8_t *b, uint16_t N)
{
    uint16_t n = oofs_nd_count(b);
    return (uint16_t)(N - 2 * (n + 1) - oofs_nd_off(b, N, n));
}

void oofs_nd_init(uint8_t *b, uint16_t N, uint8_t kind, uint8_t height)
{
    memset(b, 0, N);
    b[8] = kind;
    b[9] = height;
    set_off(b, N, 0, OOFS_ND_DESC);
}

int oofs_nd_insert(uint8_t *b, uint16_t N, uint16_t i, const uint8_t *rec, uint16_t len)
{
    uint16_t n = oofs_nd_count(b), start, end;
    int j;

    if (len & 1)
        return OOFS_EINVAL;
    if (i > n || oofs_nd_room(b, N) < len + 2)
        return OOFS_ENOSPC;
    start = oofs_nd_off(b, N, i);
    end = oofs_nd_off(b, N, n);
    memmove(b + start + len, b + start, end - start);
    memcpy(b + start, rec, len);
    for (j = n; j >= (int)i; j--)
        set_off(b, N, (uint16_t)(j + 1), (uint16_t)(oofs_nd_off(b, N, (uint16_t)j) + len));
    oofs_put16le(b + 10, (uint16_t)(n + 1));
    return OOFS_OK;
}

/* Take records from to from + cnt - 1 out of b, closing the gap and zeroing what is freed. */
static void remove_range(uint8_t *b, uint16_t N, uint16_t from, uint16_t cnt)
{
    uint16_t n = oofs_nd_count(b), start = oofs_nd_off(b, N, from), end = oofs_nd_off(b, N, n);
    uint16_t bytes = (uint16_t)(oofs_nd_off(b, N, (uint16_t)(from + cnt)) - start), j;

    memmove(b + start, b + start + bytes, end - start - bytes);
    memset(b + end - bytes, 0, bytes);
    for (j = (uint16_t)(from + cnt); j <= n; j++)
        set_off(b, N, (uint16_t)(j - cnt), (uint16_t)(oofs_nd_off(b, N, j) - bytes));
    for (j = (uint16_t)(n - cnt + 1); j <= n; j++)
        set_off(b, N, j, 0);
    oofs_put16le(b + 10, (uint16_t)(n - cnt));
}

void oofs_nd_remove(uint8_t *b, uint16_t N, uint16_t i)
{
    remove_range(b, N, i, 1);
}

void oofs_nd_move(uint8_t *src, uint16_t from, uint16_t cnt, uint8_t *dst, uint16_t at, uint16_t N)
{
    uint16_t dn = oofs_nd_count(dst), s0 = oofs_nd_off(src, N, from);
    uint16_t bytes = (uint16_t)(oofs_nd_off(src, N, (uint16_t)(from + cnt)) - s0);
    uint16_t start = oofs_nd_off(dst, N, at), end = oofs_nd_off(dst, N, dn), k;
    int j;

    if (!cnt)
        return;
    memmove(dst + start + bytes, dst + start, end - start);
    memcpy(dst + start, src + s0, bytes);
    for (j = dn; j >= (int)at; j--)
        set_off(dst, N, (uint16_t)(j + cnt), (uint16_t)(oofs_nd_off(dst, N, (uint16_t)j) + bytes));
    for (k = 0; k < cnt; k++)
        set_off(dst, N, (uint16_t)(at + k), (uint16_t)(start + oofs_nd_off(src, N, (uint16_t)(from + k)) - s0));
    oofs_put16le(dst + 10, (uint16_t)(dn + cnt));
    remove_range(src, N, from, cnt);
}

int oofs_nd_valid(const uint8_t *b, uint16_t N)
{
    uint16_t n = oofs_nd_count(b), i, o, prev;

    if ((uint32_t)2 * (n + 1) > (uint32_t)N - OOFS_ND_DESC)
        return 0;
    if (oofs_nd_off(b, N, 0) != OOFS_ND_DESC)
        return 0;
    prev = OOFS_ND_DESC;
    for (i = 1; i <= n; i++) {
        o = oofs_nd_off(b, N, i);
        if (o <= prev || (o & 1))
            return 0;
        prev = o;
    }
    return prev <= N - 2 * (n + 1);
}

/* ---- The tree on the volume ---- */

uint32_t oofs_map0_bits(uint16_t N)
{
    return ((uint32_t)N - 86) * 8;
}

uint32_t oofs_mapn_bits(uint16_t N)
{
    return ((uint32_t)N - 20) * 8;
}

const struct oofs_extent *oofs_tree_extents(const struct oofs *v, uint8_t tree, uint32_t *length)
{
    if (tree == OOFS_TREE_CATALOG) {
        *length = v->hdr.catalog_length;
        return v->hdr.catalog_extents;
    }
    *length = v->hdr.extents_length;
    return v->hdr.extents_extents;
}

static struct oofs_extent *tree_extents_w(struct oofs *v, uint8_t tree, uint32_t **length)
{
    if (tree == OOFS_TREE_CATALOG) {
        *length = &v->hdr.catalog_length;
        return v->hdr.catalog_extents;
    }
    *length = &v->hdr.extents_length;
    return v->hdr.extents_extents;
}

/* A tree as a stream: the catalog (ID 2) with the header's 8 extents and the rest in the extents tree, or the
 * extents tree (ID 3) with the header's 8 alone. */
static void tree_stream(struct oofs *v, uint8_t tree, struct oofs_stream *st)
{
    uint32_t *length;

    st->slot = tree_extents_w(v, tree, &length);
    st->id = tree == OOFS_TREE_CATALOG ? OOFS_ID_CATALOG : OOFS_ID_EXTENTS;
    st->blocks = *length >> v->hdr.block_shift;
    st->fork = 0;
    st->nslots = OOFS_HDR_EXTENTS;
}

int oofs_node_lba(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint32_t s, uint32_t *lba,
                  uint32_t *run)
{
    uint8_t ss = v->hdr.block_shift - OOFS_SECTOR_SHIFT, ns = v->hdr.node_shift - OOFS_SECTOR_SHIFT;
    uint32_t sector, left = (1UL << ns) - s, blk, brun, in;
    struct oofs_stream st;
    int err;

    if (k >= t->nodes)
        return OOFS_ECORRUPT;
    sector = (k << ns) + s;
    tree_stream(v, t->tree, &st);
    err = oofs_stream_map(v, &st, sector >> ss, &blk, &brun);
    if (err)
        return err;
    in = sector & ((1UL << ss) - 1);
    *lba = (blk << ss) + in;
    *run = (brun << ss) - in;
    if (*run > left)
        *run = left;
    return OOFS_OK;
}

static int node_io(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *buf, int write)
{
    uint32_t s = 0, n = (uint32_t)OOFS_NSIZE(v) >> OOFS_SECTOR_SHIFT, lba, run;
    int err;

    while (s < n) {
        err = oofs_node_lba(v, t, k, s, &lba, &run);
        if (!err)
            err = write ? oofs_write_sectors(v, lba, run, buf) : oofs_read_sectors(v, lba, run, buf);
        if (err)
            return err;
        s += run;
        buf += run << OOFS_SECTOR_SHIFT;
    }
    return OOFS_OK;
}

int oofs_node_read(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *buf)
{
    if (buf == v->node)
        v->held = 0;
    if (buf == v->node2)
        v->held2 = 0;
    return node_io(v, t, k, buf, 0);
}

int oofs_node_write(struct oofs *v, const struct oofs_tree *t, uint32_t k, const uint8_t *buf)
{
    return node_io(v, t, k, (uint8_t *)buf, 1);
}

/* Read sector s of node k into v->sec; its LBA in *lba. */
static int sec_read(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint32_t s, uint32_t *lba)
{
    uint32_t run;
    int err = oofs_node_lba(v, t, k, s, lba, &run);

    if (err)
        return err;
    return oofs_read_sectors(v, *lba, 1, v->sec);
}

int oofs_node_link(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t field, uint32_t to)
{
    uint32_t lba;
    int err = sec_read(v, t, k, 0, &lba);

    if (err)
        return err;
    oofs_put32le(v->sec + field, to);
    return oofs_write_sectors(v, lba, 1, v->sec);
}

int oofs_tree_load(struct oofs *v, uint8_t tree, struct oofs_tree *t, const char **why)
{
    uint16_t N = OOFS_NSIZE(v);
    uint32_t length;
    const uint8_t *n = v->node, *hr = v->node + OOFS_ND_DESC;
    int err, k;

    memset(t, 0, sizeof *t);
    t->tree = tree;
    oofs_tree_extents(v, tree, &length);
    t->nodes = length >> v->hdr.node_shift;
    err = oofs_node_read(v, t, 0, v->node);
    if (err)
        return err;
    *why = "its header node is malformed";
    if (n[8] != OOFS_NK_HEADER || n[9] != 0 || oofs_nd_count(n) != 2 || oofs_get32le(n + 4) != 0
        || oofs_get32le(n + 12) != 0 || oofs_nd_off(n, N, 0) != 16 || oofs_nd_off(n, N, 1) != 80
        || oofs_nd_off(n, N, 2) != N - 6)
        return OOFS_ECORRUPT;
    t->root = oofs_get32le(hr + 0);
    t->first_leaf = oofs_get32le(hr + 4);
    t->last_leaf = oofs_get32le(hr + 8);
    t->records = oofs_get32le(hr + 12);
    t->free_nodes = oofs_get32le(hr + 20);
    t->depth = oofs_get16le(hr + 28);
    *why = "its header record is malformed";
    if (oofs_get32le(hr + 16) != t->nodes || oofs_get16le(hr + 24) != N || hr[30] != tree
        || oofs_get16le(hr + 26) != (tree == OOFS_TREE_CATALOG ? OOFS_CAT_MAX_KEY : OOFS_EXT_MAX_KEY)
        || t->depth > OOFS_MAX_DEPTH || t->root >= t->nodes || t->first_leaf >= t->nodes
        || t->last_leaf >= t->nodes || t->free_nodes >= t->nodes
        || (t->root == 0) != (t->depth == 0)
        || (t->root == 0) != (t->first_leaf == 0) || (t->root == 0) != (t->last_leaf == 0)
        || (t->root == 0) != (t->records == 0))
        return OOFS_ECORRUPT;
    for (k = 31; k < 64; k++)
        if (hr[k])
            return OOFS_ECORRUPT;
    *why = 0;
    return OOFS_OK;
}

int oofs_tree_flush(struct oofs *v, struct oofs_tree *t)
{
    uint8_t *hr = v->sec + OOFS_ND_DESC;
    uint32_t lba;
    int err;

    if (!t->dirty)
        return OOFS_OK;
    err = sec_read(v, t, 0, 0, &lba);
    if (err)
        return err;
    oofs_put32le(hr + 0, t->root);
    oofs_put32le(hr + 4, t->first_leaf);
    oofs_put32le(hr + 8, t->last_leaf);
    oofs_put32le(hr + 12, t->records);
    oofs_put32le(hr + 16, t->nodes);
    oofs_put32le(hr + 20, t->free_nodes);
    oofs_put16le(hr + 28, t->depth);
    err = oofs_write_sectors(v, lba, 1, v->sec);
    if (!err)
        t->dirty = 0;
    return err;
}

/* ---- The map ---- */

/* Where node k's map bit is: the node holding it, and the byte in that node. The map's continuation is found by
 * the header node's next chain, as the spec says, wherever the map nodes are. */
static int map_where(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint32_t *node, uint32_t *byte)
{
    uint16_t N = OOFS_NSIZE(v);
    uint32_t c0 = oofs_map0_bits(N), cn = oofs_mapn_bits(N), m, cur = 0, lba;
    int err;

    if (k >= t->nodes)
        return OOFS_ECORRUPT;
    if (k < c0) {
        *node = 0;
        *byte = OOFS_MAP0_OFF + k / 8;
        return OOFS_OK;
    }
    for (m = (k - c0) / cn + 1; m; m--) {
        err = sec_read(v, t, cur, 0, &lba);
        if (err)
            return err;
        cur = oofs_get32le(v->sec);
        if (cur == 0 || cur >= t->nodes)
            return OOFS_ECORRUPT;
    }
    err = sec_read(v, t, cur, 0, &lba);
    if (err)
        return err;
    if (v->sec[8] != OOFS_NK_MAP)
        return OOFS_ECORRUPT;
    *node = cur;
    *byte = OOFS_ND_DESC + ((k - c0) % cn) / 8;
    return OOFS_OK;
}

/* Read node k's map bit's sector into v->sec: the LBA, and the byte within the sector. */
static int map_sector(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint32_t *lba, uint16_t *at)
{
    uint32_t node, byte;
    int err = map_where(v, t, k, &node, &byte);

    if (err)
        return err;
    err = sec_read(v, t, node, byte >> OOFS_SECTOR_SHIFT, lba);
    *at = (uint16_t)(byte & (OOFS_SECTOR - 1));
    return err;
}

int oofs_map_get(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *bit)
{
    uint32_t lba;
    uint16_t at;
    int err = map_sector(v, t, k, &lba, &at);

    if (!err)
        *bit = (uint8_t)((v->sec[at] >> (k & 7)) & 1);
    return err;
}

static int map_set(struct oofs *v, struct oofs_tree *t, uint32_t k, uint8_t to)
{
    uint32_t lba;
    uint16_t at;
    uint8_t m = (uint8_t)(1u << (k & 7));
    int err = map_sector(v, t, k, &lba, &at);

    if (err)
        return err;
    if (((v->sec[at] & m) != 0) == to)
        return OOFS_ECORRUPT;
    v->sec[at] ^= m;
    err = oofs_write_sectors(v, lba, 1, v->sec);
    if (err)
        return err;
    if (to)
        t->free_nodes--;
    else
        t->free_nodes++;
    t->dirty = 1;
    return OOFS_OK;
}

int oofs_node_free(struct oofs *v, struct oofs_tree *t, uint32_t k)
{
    if (k == 0)
        return OOFS_ECORRUPT;
    return map_set(v, t, k, 0);
}

int oofs_node_alloc(struct oofs *v, struct oofs_tree *t, uint32_t *out)
{
    uint16_t N = OOFS_NSIZE(v), at;
    uint32_t region = 0, off = OOFS_MAP0_OFF, base = 0, cap = oofs_map0_bits(N), i, lba, run;
    uint8_t x;
    int err, bit;

    if (!t->free_nodes)
        return OOFS_ENOSPC;
    for (;;) {
        /* the bytes of this region's map, a sector at a time */
        for (i = 0; i < cap / 8 && base + i * 8 < t->nodes; i++) {
            if (i == 0 || ((off + i) & (OOFS_SECTOR - 1)) == 0) {
                err = oofs_node_lba(v, t, region, (off + i) >> OOFS_SECTOR_SHIFT, &lba, &run);
                if (!err)
                    err = oofs_read_sectors(v, lba, 1, v->sec);
                if (err)
                    return err;
            }
            at = (uint16_t)((off + i) & (OOFS_SECTOR - 1));
            x = v->sec[at];
            if (x == 0xFF)
                continue;
            for (bit = 0; bit < 8 && (x >> bit) & 1; bit++)
                ;
            if (base + i * 8 + (uint32_t)bit >= t->nodes)
                break;
            *out = base + i * 8 + (uint32_t)bit;
            return map_set(v, t, *out, 1);
        }
        /* the next map node */
        base += cap;
        if (base >= t->nodes)
            return OOFS_ECORRUPT;       /* free_nodes counted a node the map hasn't */
        err = oofs_node_lba(v, t, region, 0, &lba, &run);
        if (!err)
            err = oofs_read_sectors(v, lba, 1, v->sec);
        if (err)
            return err;
        region = oofs_get32le(v->sec);
        if (region == 0 || region >= t->nodes)
            return OOFS_ECORRUPT;
        off = OOFS_ND_DESC;
        cap = oofs_mapn_bits(N);
    }
}

/* ---- Growing a tree ---- */

#define GROW_MIN 8      /* nodes: the least a tree grows by (raised at F2: format.md, point 26) */

/* Make node k a map node, its own bit set, and link it after the chain's last. */
static int add_map_node(struct oofs *v, struct oofs_tree *t, uint32_t k)
{
    uint16_t N = OOFS_NSIZE(v);
    uint32_t cur = 0, nx, lba, steps = 0;
    int err;

    oofs_nd_init(v->node, N, OOFS_NK_MAP, 0);
    oofs_put16le(v->node + 10, 1);
    oofs_put16le(v->node + N - 4, (uint16_t)(N - 4));
    v->node[OOFS_ND_DESC] = 1;      /* k is the first node it covers */
    err = oofs_node_write(v, t, k, v->node);
    if (err)
        return err;
    for (;;) {
        err = sec_read(v, t, cur, 0, &lba);
        if (err)
            return err;
        nx = oofs_get32le(v->sec);
        if (nx == 0)
            break;
        if (nx >= t->nodes || ++steps > t->nodes)
            return OOFS_ECORRUPT;
        cur = nx;
    }
    oofs_put32le(v->sec, k);
    err = oofs_write_sectors(v, lba, 1, v->sec);
    if (err)
        return err;
    t->free_nodes--;
    return OOFS_OK;
}

int oofs_tree_grow(struct oofs *v, struct oofs_tree *t, uint32_t nodes)
{
    uint16_t N = OOFS_NSIZE(v);
    uint8_t bs = v->hdr.block_shift, ns = v->hdr.node_shift;
    uint32_t unit = ns > bs ? 1UL << (ns - bs) : 1;          /* blocks a unit: a node, or a block */
    uint32_t per = bs > ns ? 1UL << (bs - ns) : 1;           /* nodes a unit */
    uint32_t units = (nodes + per - 1) / per, *length, start, got, old, c0, cn, b, end;
    struct oofs_stream st;
    uint8_t free_at = 1;
    int last, err;

    if (v->mounted != 2)
        return OOFS_EROFS;
    tree_stream(v, t->tree, &st);
    tree_extents_w(v, t->tree, &length);
    if (!st.slot[0].count)
        return OOFS_ECORRUPT;
    if (units > (0xFFFFFFFFUL - *length) / ((uint32_t)unit << bs))
        return OOFS_ENOSPC;
    if (t->tree == OOFS_TREE_CATALOG && st.slot[OOFS_HDR_EXTENTS - 1].count) {
        /* the catalog's extents past the header's 8 are in the extents tree: room there first (point 32) */
        err = oofs_tree_reserve(v, &v->ext, (uint32_t)v->ext.depth + 1);
        if (err)
            return err;
    }
    for (last = OOFS_HDR_EXTENTS - 1; !st.slot[last].count; last--)
        ;
    end = st.slot[last].start + st.slot[last].count;
    if (st.slot[OOFS_HDR_EXTENTS - 1].count && st.blocks > 0) {
        /* the last extent may be in the overflow tree: its end, mapped */
        err = oofs_stream_map(v, &st, st.blocks - 1, &end, &b);
        if (err)
            return err;
        end++;
    }
    /* as a stream's (stream.c, take): on from the end if the block there is free, else a run of all that is
     * wanted, else the first run of a unit or more */
    err = end < v->hdr.total_blocks ? oofs_bm_get(v, end, &free_at) : OOFS_OK;
    if (err)
        return err;
    if (end < v->hdr.total_blocks && !free_at)
        err = oofs_bm_alloc(v, end, unit, units * unit, &start, &got);
    else
        err = oofs_bm_alloc(v, end, units * unit, units * unit, &start, &got);
    if (err == OOFS_ENOSPC && (free_at || units > 1))
        err = oofs_bm_alloc(v, end, unit, units * unit, &start, &got);
    if (err)
        return err;
    if (got % unit) {
        err = oofs_bm_free(v, start + got - got % unit, got % unit);
        if (err)
            return err;
        got -= got % unit;
    }
    err = oofs_stream_add(v, &st, start, got);
    if (err) {
        /* the extents tree's 8 are all it has (or the overflow tree failed) */
        b = (uint32_t)oofs_bm_free(v, start, got);
        return b ? (int)b : err;
    }
    *length += got << bs;
    old = t->nodes;
    t->nodes = *length >> ns;
    t->free_nodes += t->nodes - old;
    t->dirty = 1;

    /* a map node at the first node of each stretch of the map the new nodes reach */
    c0 = oofs_map0_bits(N);
    cn = oofs_mapn_bits(N);
    for (b = c0; b < t->nodes; b += cn) {
        if (b >= old) {
            err = add_map_node(v, t, b);
            if (err)
                return err;
        }
        if (cn > 0xFFFFFFFFUL - b)
            break;
    }

    /* the header names the tree's extents: both copies are written now (format.md, the volume header) */
    err = oofs_tree_flush(v, t);
    if (!err)
        err = oofs_bm_flush(v);
    if (!err)
        err = oofs_hdr_write(v, &v->hdr, 0);
    if (!err)
        err = oofs_hdr_write(v, &v->hdr, 1);
    if (!err)
        err = oofs_barrier(v);
    if (!err)
        v->hdr_dirty = 0;
    return err;
}

int oofs_tree_reserve(struct oofs *v, struct oofs_tree *t, uint32_t need)
{
    uint32_t want, was;
    int err;

    while (t->free_nodes < need) {
        want = need - t->free_nodes > GROW_MIN ? need - t->free_nodes : GROW_MIN;
        /* the extents tree has only the header's 8 extents: it grows by its own size at least, so that they reach
         * 2^8 times its first (point 32) */
        if (t->tree == OOFS_TREE_EXTENTS && want < t->nodes)
            want = t->nodes;
        was = t->nodes;
        err = oofs_tree_grow(v, t, want);
        if (err)
            return err;
        if (t->nodes == was)
            return OOFS_ENOSPC;     /* no progress: never, as a growth adds a unit at least */
    }
    return OOFS_OK;
}
