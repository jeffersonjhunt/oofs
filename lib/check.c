/* check.c: what fsck.oofs checks in F1: both headers, the bitmap against the reserved areas and the trees' extents,
 * the free count, CLEAN and DAMAGED, and the trees' header nodes. It repairs, when asked, only the alternate header
 * (from a good primary) and the free count. */
#include <string.h>
#include "oofs.h"

#define SHOW_BLOCKS 8       /* blocks named a finding before they are only counted */

struct chk {
    struct oofs *v;
    oofs_report_fn report;
    void *user;
    struct oofs_check_result *r;
};

static void info(struct chk *c, const char *fmt, uint32_t a, uint32_t b)
{
    if (c->report)
        c->report(c->user, OOFS_CHK_INFO, fmt, a, b);
}

static void error(struct chk *c, const char *fmt, uint32_t a, uint32_t b)
{
    c->r->errors++;
    if (c->report)
        c->report(c->user, OOFS_CHK_ERROR, fmt, a, b);
}

static void fixed(struct chk *c, const char *fmt, uint32_t a, uint32_t b)
{
    c->r->fixed++;
    if (c->report)
        c->report(c->user, OOFS_CHK_FIXED, fmt, a, b);
}

/* The bytes both copies must agree on: all but copy, the flags, the counters, the dates but created, and the
 * writer, which may lag in the alternate; and the CRC. */
static int copies_agree(const uint8_t *p, const uint8_t *a)
{
    return memcmp(p, a, 0x009) == 0 && memcmp(p + 0x00C, a + 0x00C, 4) == 0 && memcmp(p + 0x024, a + 0x024, 4) == 0
        && memcmp(p + 0x034, a + 0x034, 0x1FC - 0x034) == 0;
}

static void header_error(struct chk *c, const char *which, int err, const char *why, const struct oofs_hdr *h)
{
    switch (err) {
    case OOFS_EIO:
        error(c, which[0] == 'p' ? "the primary header can't be read" : "the alternate header can't be read", 0, 0);
        break;
    case OOFS_ENOTOOFS:
        error(c, which[0] == 'p' ? "the primary header has no OOFS magic"
                                 : "the alternate header has no OOFS magic", 0, 0);
        break;
    case OOFS_EVERSION:
        error(c, which[0] == 'p' ? "the primary header is format version %lu; this is version %lu"
                                 : "the alternate header is format version %lu; this is version %lu",
              h->version, OOFS_VERSION);
        break;
    case OOFS_ECORRUPT:
        if (why) {
            error(c, which[0] == 'p' ? "the primary header fails a check:" : "the alternate header fails a check:",
                  0, 0);
            info(c, why, 0, 0);
        } else {
            error(c, which[0] == 'p' ? "the primary header's CRC is wrong"
                                     : "the alternate header's CRC is wrong", 0, 0);
        }
        break;
    default:
        break;
    }
}

/* Read one header copy and check it: 0, or the error. why gets the check's reason. */
static int load_copy(struct oofs *v, uint32_t lba, uint8_t copy, struct oofs_hdr *h, const char **why)
{
    int err = oofs_hdr_read(v, lba, h);

    *why = 0;
    if (err)
        return err;
    if (h->copy != copy) {
        *why = copy ? "copy isn't 1 at the volume's end" : "copy isn't 0 at byte 1024";
        return OOFS_ECORRUPT;
    }
    return oofs_hdr_check(h, v->dev->sectors, why);
}

/* Read sectors of a tree's stream through the header's extents. */
static int tree_read(struct oofs *v, const struct oofs_extent *e, uint32_t sector, uint32_t count, uint8_t *buf)
{
    uint8_t ss = v->hdr.block_shift - OOFS_SECTOR_SHIFT;
    uint32_t base, len;
    int i, err;

    while (count) {
        base = 0;
        for (i = 0; i < OOFS_HDR_EXTENTS && e[i].count; i++) {
            len = e[i].count << ss;
            if (sector < base + len)
                break;
            base += len;
        }
        if (i == OOFS_HDR_EXTENTS || !e[i].count)
            return OOFS_ECORRUPT;
        err = oofs_read_sectors(v, (e[i].start << ss) + (sector - base), 1, buf);
        if (err)
            return err;
        sector++;
        count--;
        buf += OOFS_SECTOR;
    }
    return OOFS_OK;
}

/* A tree's header node (spec/format.md, "The header node"). */
static void check_tree_header(struct chk *c, uint8_t tree, const struct oofs_extent *e, uint32_t length)
{
    struct oofs *v = c->v;
    uint32_t nsize = 1UL << v->hdr.node_shift, nodes = length >> v->hdr.node_shift, used = 0, k;
    uint32_t root, records, cover;
    uint16_t depth;
    const uint8_t *n = v->node, *hr = v->node + 16;
    int bad = 0, err;

    err = tree_read(v, e, 0, nsize >> OOFS_SECTOR_SHIFT, v->node);
    if (err == OOFS_EIO) {
        error(c, tree == OOFS_TREE_CATALOG ? "the catalog's header node can't be read"
                                           : "the extents tree's header node can't be read", 0, 0);
        return;
    }
    if (n[8] != OOFS_NK_HEADER || n[9] != 0 || oofs_get16le(n + 10) != 2 || oofs_get32le(n + 4) != 0
        || oofs_get32le(n + 12) != 0 || oofs_get16le(n + nsize - 2) != 16 || oofs_get16le(n + nsize - 4) != 80
        || oofs_get16le(n + nsize - 6) != nsize - 6)
        bad = 1;
    root = oofs_get32le(hr + 0);
    records = oofs_get32le(hr + 12);
    depth = oofs_get16le(hr + 28);
    if (oofs_get32le(hr + 16) != nodes || oofs_get16le(hr + 24) != nsize || hr[30] != tree
        || oofs_get16le(hr + 26) != (tree == OOFS_TREE_CATALOG ? OOFS_CAT_MAX_KEY : OOFS_EXT_MAX_KEY)
        || depth > OOFS_MAX_DEPTH || root >= nodes || oofs_get32le(hr + 4) >= nodes || oofs_get32le(hr + 8) >= nodes
        || (root == 0) != (depth == 0) || (root == 0 && (records || oofs_get32le(hr + 4) || oofs_get32le(hr + 8))))
        bad = 1;
    for (k = 31; k < 64; k++)
        if (hr[k])
            bad = 1;
    if (bad) {
        error(c, tree == OOFS_TREE_CATALOG ? "the catalog's header node is malformed"
                                           : "the extents tree's header node is malformed", 0, 0);
        return;
    }
    cover = (nsize - 86) * 8;
    if (nodes > cover || oofs_get32le(n) != 0) {
        info(c, tree == OOFS_TREE_CATALOG ? "the catalog has map nodes: checking them is F2's"
                                          : "the extents tree has map nodes: checking them is F2's", 0, 0);
        return;
    }
    for (k = 0; k < cover; k++) {
        uint8_t bit = (uint8_t)((n[80 + k / 8] >> (k % 8)) & 1);
        if (k >= nodes && bit) {
            error(c, tree == OOFS_TREE_CATALOG ? "the catalog's map has a bit set past its nodes"
                                               : "the extents tree's map has a bit set past its nodes", 0, 0);
            return;
        }
        used += bit;
    }
    if (!(n[80] & 1))
        error(c, tree == OOFS_TREE_CATALOG ? "the catalog's map doesn't hold its header node"
                                           : "the extents tree's map doesn't hold its header node", 0, 0);
    if (oofs_get32le(hr + 20) != nodes - used)
        error(c, tree == OOFS_TREE_CATALOG ? "the catalog's free_nodes is %lu; its map has %lu free"
                                           : "the extents tree's free_nodes is %lu; its map has %lu free",
              oofs_get32le(hr + 20), nodes - used);
    if (tree == OOFS_TREE_EXTENTS && root != 0)
        error(c, "the extents tree has records: checking them is F2's, and its extents aren't in the bitmap check",
              0, 0);
    if (tree == OOFS_TREE_CATALOG && root == 0)
        error(c, "the catalog is empty: it has no root folder", 0, 0);
}

/* Whether block b is in an area the header names (the head, the bitmap, the log, the trees' extents, the last
 * block), and the next block where that may change. */
static uint8_t held(const struct oofs_hdr *h, uint32_t b, uint32_t *until)
{
    uint32_t next = h->total_blocks;
    int i;

#define AREA(st, ct) do { uint32_t s_ = (st), e_ = (st) + (ct); \
        if ((ct) && b >= s_ && b < e_) { *until = e_; return 1; } \
        if ((ct) && s_ > b && s_ < next) next = s_; } while (0)
    AREA(0, oofs_head_blocks(h->block_shift));
    AREA(h->bitmap_start, h->bitmap_blocks);
    AREA(h->log_start, h->log_blocks);
    for (i = 0; i < OOFS_HDR_EXTENTS; i++) {
        AREA(h->extents_extents[i].start, h->extents_extents[i].count);
        AREA(h->catalog_extents[i].start, h->catalog_extents[i].count);
    }
    AREA(h->total_blocks - 1, 1);
#undef AREA
    *until = next;
    return 0;
}

/* The bitmap against the areas the header names; counts its 0s into *zeros. */
static int check_bitmap(struct chk *c, uint32_t *zeros)
{
    struct oofs *v = c->v;
    struct oofs_hdr *h = &v->hdr;
    uint32_t s, sectors, blk = 0, nfree = 0, stray = 0, lost = 0, past = 0, j, until = 0;
    uint8_t ss = h->block_shift - OOFS_SECTOR_SHIFT, want = 0;
    int err;

    sectors = h->bitmap_blocks << ss;
    for (s = 0; s < sectors; s++) {
        err = oofs_read_sectors(v, (h->bitmap_start << ss) + s, 1, v->sec);
        if (err)
            return err;
        for (j = 0; j < OOFS_SECTOR * 8UL; j++, blk++) {
            uint8_t bit = (uint8_t)((v->sec[j >> 3] >> (j & 7)) & 1);
            if (blk >= h->total_blocks) {
                if (bit)
                    past++;
                continue;
            }
            if (blk == until)
                want = held(h, blk, &until);
            if (!bit)
                nfree++;
            if (bit == want)
                continue;
            if (bit) {
                if (++stray <= SHOW_BLOCKS)
                    error(c, "block %lu is in use in the bitmap, but nothing holds it", blk, 0);
            } else {
                if (++lost <= SHOW_BLOCKS)
                    error(c, "block %lu is free in the bitmap, but a reserved area or tree holds it", blk, 0);
            }
        }
    }
    if (stray > SHOW_BLOCKS)
        error(c, "... %lu blocks in all in use that nothing holds", stray, 0);
    if (lost > SHOW_BLOCKS)
        error(c, "... %lu blocks in all free that are held", lost, 0);
    if (past)
        error(c, "%lu bits past the volume's last block are set in the bitmap", past, 0);
    *zeros = nfree;
    return OOFS_OK;
}

int oofs_check(struct oofs *v, uint8_t flags, oofs_report_fn report, void *report_user,
               struct oofs_check_result *r)
{
    struct chk c;
    const char *why;
    uint32_t alt_lba = 0, zeros, alt_errors = 0;
    int perr, aerr, fix_alt = 0, fix_free = 0, err;

    c.v = v;
    c.report = report;
    c.user = report_user;
    c.r = r;
    memset(r, 0, sizeof *r);
    if (v->mounted)
        return OOFS_EBUSY;
    if (!v->node || v->node_size < 2 * OOFS_HDR_SIZE)
        return OOFS_EINVAL;

    /* The headers. */
    perr = v->dev->sectors > OOFS_HDR_SECTOR ? load_copy(v, OOFS_HDR_SECTOR, 0, &v->hdr, &why) : OOFS_EIO;
    if (perr == OOFS_EIO && v->dev->sectors > OOFS_HDR_SECTOR)
        return OOFS_EIO;
    if (perr)
        header_error(&c, "primary", perr, why, &v->hdr);
    if (!perr) {
        /* The primary's bytes wait in the node buffer while the alternate is read into v->hdr. */
        uint8_t *pb = v->node + OOFS_HDR_SIZE;
        memcpy(pb, v->sec, OOFS_HDR_SIZE);
        alt_lba = oofs_alt_sector(v->hdr.total_blocks, v->hdr.block_shift);
        aerr = load_copy(v, alt_lba, 1, &v->hdr, &why);
        if (aerr == OOFS_EIO)
            return OOFS_EIO;
        alt_errors = r->errors;
        if (aerr)
            header_error(&c, "alternate", aerr, why, &v->hdr);
        else if (!copies_agree(pb, v->sec))
            error(&c, "the alternate header differs from the primary in a field they must share", 0, 0);
        alt_errors = r->errors - alt_errors;
        fix_alt = alt_errors != 0;
        oofs_hdr_decode(pb, &v->hdr);
    } else {
        aerr = oofs_hdr_find_alt(v, &v->hdr, &alt_lba);
        if (aerr == OOFS_EIO)
            return OOFS_EIO;
        if (aerr) {
            error(&c, "no good copy of the volume header: nothing more can be checked", 0, 0);
            return perr == OOFS_EVERSION ? OOFS_EVERSION : OOFS_OK;
        }
        info(&c, "the alternate header at sector %lu is good; reading the volume through it", alt_lba, 0);
        info(&c, "restoring the primary from it waits for F2's catalog check (its next_id may lag)", 0, 0);
        r->used_alternate = 1;
    }
    if (v->node_size < (1UL << v->hdr.node_shift))
        return OOFS_EINVAL;

    /* The flags. */
    if (v->hdr.volume_flags & OOFS_VF_DAMAGED)
        error(&c, "the volume is marked DAMAGED", 0, 0);
    if (!(v->hdr.volume_flags & OOFS_VF_CLEAN))
        error(&c, "the volume wasn't cleanly unmounted (CLEAN is clear)", 0, 0);
    if (v->hdr.volume_flags & OOFS_VF_LOCKED)
        info(&c, "the volume is LOCKED", 0, 0);

    /* The trees' header nodes, then the bitmap and the free count. */
    check_tree_header(&c, OOFS_TREE_EXTENTS, v->hdr.extents_extents, v->hdr.extents_length);
    check_tree_header(&c, OOFS_TREE_CATALOG, v->hdr.catalog_extents, v->hdr.catalog_length);
    err = check_bitmap(&c, &zeros);
    if (err)
        return err;
    if (zeros != v->hdr.free_blocks) {
        if ((flags & OOFS_CHK_REPAIR) && !r->used_alternate)
            fix_free = 1;
        else
            error(&c, "free_blocks is %lu; the bitmap has %lu free", v->hdr.free_blocks, zeros);
    }

    /* The repairs: the primary's free count, then the alternate from the primary. */
    if (fix_free) {
        uint32_t was = v->hdr.free_blocks;
        v->hdr.free_blocks = zeros;
        err = oofs_hdr_write(v, &v->hdr, 0);
        if (!err)
            err = oofs_barrier(v);
        if (err)
            return err;
        fixed(&c, "free_blocks was %lu; set to the bitmap's %lu", was, zeros);
    }
    if (fix_alt && (flags & OOFS_CHK_REPAIR)) {
        err = oofs_hdr_write(v, &v->hdr, 1);
        if (!err)
            err = oofs_barrier(v);
        if (err)
            return err;
        r->errors -= alt_errors;
        fixed(&c, "the alternate header rewritten from the primary", 0, 0);
    }
    return OOFS_OK;
}
