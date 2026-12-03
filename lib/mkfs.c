/* mkfs.c: making a volume (spec/format.md, "A new volume"). The layout: the boot area and the header, the bitmap,
 * the intent log, the extents tree (its header node), the catalog (its header node and a leaf holding the root
 * folder and its thread), free blocks, and the last block for the alternate header. */
#include <string.h>
#include "oofs.h"

static uint32_t div_up(uint32_t a, uint32_t b)
{
    return a / b + (a % b != 0);
}

uint16_t oofs_mkfs_default_log(uint32_t total_blocks, uint8_t block_shift, uint8_t node_shift)
{
    uint32_t nodes_blocks = div_up(16UL << node_shift, 1UL << block_shift);   /* 16 nodes, in blocks */

    if (nodes_blocks * 2 <= total_blocks / 8)
        return 32;
    if (nodes_blocks <= total_blocks / 8)
        return 16;
    return 0;
}

int oofs_mkfs_layout(const struct oofs_mkfs_opts *o, uint32_t created, struct oofs_hdr *h)
{
    uint32_t total = o->total_blocks, bsize, nsize, head, bmb, logb, extb, catb, b;

    if (o->block_shift < OOFS_BLOCK_SHIFT_MIN || o->block_shift > OOFS_BLOCK_SHIFT_MAX
        || o->node_shift < OOFS_NODE_SHIFT_MIN || o->node_shift > OOFS_NODE_SHIFT_MAX
        || (o->log_nodes != 0 && o->log_nodes < 16))
        return OOFS_EINVAL;
    if (oofs_name_check(o->name, o->name_length, OOFS_VOLNAME_MAX))
        return OOFS_ENAME;
    if (total > (0xFFFFFFFFUL >> (o->block_shift - OOFS_SECTOR_SHIFT)))
        return OOFS_ERANGE;
    bsize = 1UL << o->block_shift;
    nsize = 1UL << o->node_shift;
    head = oofs_head_blocks(o->block_shift);
    bmb = div_up(total, bsize * 8);
    logb = div_up((uint32_t)o->log_nodes * nsize, bsize);
    extb = div_up(nsize, bsize);
    catb = div_up(2 * nsize, bsize);
    if (total < 1 || total - 1 < head || total - 1 - head < bmb || total - 1 - head - bmb < logb
        || total - 1 - head - bmb - logb < extb + catb)
        return OOFS_ENOSPC;

    memset(h, 0, sizeof *h);
    h->version = OOFS_VERSION;
    h->block_shift = o->block_shift;
    h->node_shift = o->node_shift;
    h->volume_flags = OOFS_VF_CLEAN;
    h->total_blocks = total;
    h->free_blocks = total - (head + bmb + logb + extb + catb + 1);
    h->next_id = OOFS_FIRST_ID;
    h->change = 1;
    h->created = h->modified = created;
    b = head;
    h->bitmap_start = b;
    h->bitmap_blocks = bmb;
    b += bmb;
    h->log_start = logb ? b : 0;
    h->log_blocks = logb;
    b += logb;
    h->extents_length = extb * bsize;
    h->extents_extents[0].start = b;
    h->extents_extents[0].count = extb;
    b += extb;
    h->catalog_length = catb * bsize;
    h->catalog_extents[0].start = b;
    h->catalog_extents[0].count = catb;
    h->name_length = o->name_length;
    memcpy(h->name, o->name, o->name_length);
    h->reserved_ok = 1;
    return OOFS_OK;
}

/* A tree's header node (spec/format.md, "The header node"), with nodes 0 to used - 1 in use. */
static void header_node(uint8_t *n, uint32_t nsize, uint8_t tree, uint32_t nodes, uint8_t used,
                        uint32_t root, uint32_t records, uint16_t depth)
{
    uint8_t i;

    memset(n, 0, nsize);
    n[8] = OOFS_NK_HEADER;
    oofs_put16le(n + 10, 2);
    oofs_put32le(n + 16, root);
    oofs_put32le(n + 20, root);             /* first_leaf: the root is the one leaf, or 0 */
    oofs_put32le(n + 24, root);             /* last_leaf */
    oofs_put32le(n + 28, records);
    oofs_put32le(n + 32, nodes);
    oofs_put32le(n + 36, nodes - used);
    oofs_put16le(n + 40, (uint16_t)nsize);
    oofs_put16le(n + 42, tree == OOFS_TREE_CATALOG ? OOFS_CAT_MAX_KEY : OOFS_EXT_MAX_KEY);
    oofs_put16le(n + 44, depth);
    n[46] = tree;
    for (i = 0; i < used; i++)
        n[80 + i / 8] |= (uint8_t)(1u << (i % 8));
    oofs_put16le(n + nsize - 2, 16);
    oofs_put16le(n + nsize - 4, 80);
    oofs_put16le(n + nsize - 6, (uint16_t)(nsize - 6));
}

/* The catalog's first leaf: the root folder, key (0, empty), and its thread, key (1, empty). */
static void root_leaf(uint8_t *n, uint32_t nsize, uint32_t date)
{
    uint8_t *r = n + 16 + 6;                /* the root folder's data, after its 6-byte key */
    uint8_t *t = n + 122;                   /* the thread's key */

    memset(n, 0, nsize);
    n[8] = OOFS_NK_LEAF;
    n[9] = 1;
    oofs_put16le(n + 10, 2);
    oofs_put16le(r + 0, 1);                 /* kind: folder */
    oofs_put32le(r + 4, OOFS_ID_ROOT);
    oofs_put32le(r + 16, date);             /* created */
    oofs_put32le(r + 20, date);             /* modified */
    oofs_put32le(r + 24, date);             /* accessed */
    oofs_put32le(r + 76, 1);                /* change */
    oofs_put32le(t, OOFS_ID_ROOT);          /* the thread's key: (1, empty) */
    oofs_put16le(t + 6, 3);                 /* kind: thread */
    oofs_put16le(t + 8, 1);                 /* target_kind: folder; parent 0, name_length 0 */
    oofs_put16le(n + nsize - 2, 16);
    oofs_put16le(n + nsize - 4, 122);
    oofs_put16le(n + nsize - 6, 138);
}

static int write_node(struct oofs *v, const struct oofs_extent *e, uint32_t k)
{
    uint8_t ss = v->hdr.block_shift - OOFS_SECTOR_SHIFT, ns = v->hdr.node_shift - OOFS_SECTOR_SHIFT;

    return oofs_write_sectors(v, (e->start << ss) + (k << ns), 1UL << ns, v->node);
}

int oofs_mkfs(struct oofs *v, const struct oofs_mkfs_opts *o)
{
    struct oofs_hdr *h = &v->hdr;
    uint32_t nsize, nodes, used;
    uint8_t ss;
    int err;

    if (v->mounted)
        return OOFS_EBUSY;
    err = oofs_mkfs_layout(o, oofs_now(v), h);
    if (err)
        return err;
    nsize = 1UL << h->node_shift;
    ss = h->block_shift - OOFS_SECTOR_SHIFT;
    if (!v->node || v->node_size < nsize)
        return OOFS_EINVAL;
    if ((h->total_blocks << ss) > v->dev->sectors)
        return OOFS_ENOSPC;
    memcpy(h->writer, v->writer, 4);
    used = h->total_blocks - h->free_blocks;

    /* First the old headers go, so that a volume half made is no volume. */
    err = oofs_zero_sectors(v, 0, oofs_head_blocks(h->block_shift) << ss);
    if (!err)
        err = oofs_zero_sectors(v, (h->total_blocks - 1) << ss, 1UL << ss);
    if (!err)
        err = oofs_barrier(v);
    /* The bitmap, the log and the trees, zeroed. */
    if (!err)
        err = oofs_zero_sectors(v, h->bitmap_start << ss, h->bitmap_blocks << ss);
    if (!err && h->log_blocks)
        err = oofs_zero_sectors(v, h->log_start << ss, h->log_blocks << ss);
    if (!err)
        err = oofs_zero_sectors(v, h->extents_extents[0].start << ss, h->extents_extents[0].count << ss);
    if (!err)
        err = oofs_zero_sectors(v, h->catalog_extents[0].start << ss, h->catalog_extents[0].count << ss);
    if (err)
        return err;

    /* The bitmap's 1s, through the bitmap's own code. */
    h->free_blocks = h->total_blocks;
    v->mounted = 2;
    v->bm_lba = 0;
    v->bm_dirty = 0;
    err = oofs_bm_mark(v, 0, oofs_head_blocks(h->block_shift));
    if (!err)
        err = oofs_bm_mark(v, h->bitmap_start, h->bitmap_blocks);
    if (!err && h->log_blocks)
        err = oofs_bm_mark(v, h->log_start, h->log_blocks);
    if (!err)
        err = oofs_bm_mark(v, h->extents_extents[0].start, h->extents_extents[0].count);
    if (!err)
        err = oofs_bm_mark(v, h->catalog_extents[0].start, h->catalog_extents[0].count);
    if (!err)
        err = oofs_bm_mark(v, h->total_blocks - 1, 1);
    if (!err)
        err = oofs_bm_flush(v);
    v->mounted = 0;
    v->bm_lba = 0;
    v->hdr_dirty = 0;
    if (err)
        return err;
    if (h->total_blocks - h->free_blocks != used)
        return OOFS_ECORRUPT;

    /* The trees. */
    nodes = h->extents_length >> h->node_shift;
    header_node(v->node, nsize, OOFS_TREE_EXTENTS, nodes, 1, 0, 0, 0);
    err = write_node(v, &h->extents_extents[0], 0);
    if (err)
        return err;
    nodes = h->catalog_length >> h->node_shift;
    header_node(v->node, nsize, OOFS_TREE_CATALOG, nodes, 2, 1, 2, 1);
    err = write_node(v, &h->catalog_extents[0], 0);
    if (err)
        return err;
    root_leaf(v->node, nsize, h->created);
    err = write_node(v, &h->catalog_extents[0], 1);
    if (!err)
        err = oofs_barrier(v);

    /* Last, the headers. */
    if (!err)
        err = oofs_hdr_write(v, h, 0);
    if (!err)
        err = oofs_hdr_write(v, h, 1);
    if (!err)
        err = oofs_barrier(v);
    return err;
}
