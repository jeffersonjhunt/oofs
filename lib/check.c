/* check.c: what fsck.oofs checks: both headers, the trees (walk.c), the bitmap against the reserved areas and the
 * trees' extents, the free count, the volume's counts and next_id, CLEAN and DAMAGED.
 *
 * What it repairs, when asked: the alternate header from a good primary; the free count, the file and folder
 * counts and next_id in the primary; the primary from a good alternate once the catalog has been read (point 23);
 * and, once the whole volume is checked and nothing is left wrong, CLEAN, DAMAGED and checked (point 24). At F2 the
 * whole volume is the headers, the bitmap, both trees and the catalog's records: a stream (a file's data, an
 * attribute stream, the extents tree's records) is F3's and, until then, an error. */
#include <string.h>
#include "oofs_int.h"

#define SHOW_BLOCKS 8       /* blocks named a finding before they are only counted */
#define SHOW_ERRORS 100     /* findings reported before they are only counted */

struct chk { struct oofs_chk k; };      /* F1's name for it, kept short below */

void oofs_chk_info(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b)
{
    if (c->report)
        c->report(c->user, OOFS_CHK_INFO, fmt, a, b);
}

void oofs_chk_error(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b)
{
    if (++c->r->errors <= SHOW_ERRORS && c->report)
        c->report(c->user, OOFS_CHK_ERROR, fmt, a, b);
    else if (c->r->errors == SHOW_ERRORS + 1 && c->report)
        c->report(c->user, OOFS_CHK_INFO, "more errors are counted but not shown", 0, 0);
}

#define info(c, f, a, b)  oofs_chk_info(&(c)->k, f, a, b)
#define error(c, f, a, b) oofs_chk_error(&(c)->k, f, a, b)

static void fixed(struct chk *c, const char *fmt, uint32_t a, uint32_t b)
{
    c->k.r->fixed++;
    if (c->k.report)
        c->k.report(c->k.user, OOFS_CHK_FIXED, fmt, a, b);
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
    struct oofs *v = c->k.v;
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

/* A tree: its header node, then the walk. */
static int check_tree(struct chk *c, uint8_t tree)
{
    struct oofs_tree t;
    const char *why = 0;
    int err = oofs_tree_load(c->k.v, tree, &t, &why);

    if (err == OOFS_EIO) {
        error(c, tree == OOFS_TREE_CATALOG ? "the catalog's header node can't be read"
                                           : "the extents tree's header node can't be read", 0, 0);
        return OOFS_OK;
    }
    if (err) {
        error(c, tree == OOFS_TREE_CATALOG ? "the catalog's header node fails a check:"
                                           : "the extents tree's header node fails a check:", 0, 0);
        info(c, why ? why : "its extents can't be read", 0, 0);
        return OOFS_OK;
    }
    if (tree == OOFS_TREE_CATALOG && t.root == 0) {
        error(c, "the catalog is empty: it has no root folder", 0, 0);
        return OOFS_OK;
    }
    err = oofs_walk_tree(&c->k, &t);
    if (!err && tree == OOFS_TREE_EXTENTS && t.root)
        error(c, "the extents tree has %lu records: checking them against the catalog and the bitmap is F3's",
              t.records, 0);
    return err;
}

/* The volume's counts against the catalog's and the bitmap's: each wrong one in *bad, reported unless it will be
 * repaired. */
static uint8_t check_counts(struct chk *c, uint32_t zeros, uint8_t quiet)
{
    struct oofs_hdr *h = &c->k.v->hdr;
    uint8_t bad = 0;

    if (zeros != h->free_blocks) {
        bad |= 1;
        if (!quiet)
            error(c, "free_blocks is %lu; the bitmap has %lu free", h->free_blocks, zeros);
    }
    if (!c->k.cat_walked)
        return bad;
    if (h->next_id <= c->k.max_id) {
        bad |= 2;
        if (!quiet)
            error(c, "next_id is %lu, but the catalog holds ID %lu", h->next_id, c->k.max_id);
    }
    if (h->file_count != c->k.files) {
        bad |= 4;
        if (!quiet)
            error(c, "file_count is %lu; the catalog holds %lu files", h->file_count, c->k.files);
    }
    if (h->folder_count != c->k.folders) {
        bad |= 8;
        if (!quiet)
            error(c, "folder_count is %lu; the catalog holds %lu folders", h->folder_count, c->k.folders);
    }
    return bad;
}

/* Set the counts from what the check found. */
static void set_counts(struct chk *c, uint32_t zeros, uint8_t bad)
{
    struct oofs_hdr *h = &c->k.v->hdr;

    if (bad & 1) {
        fixed(c, "free_blocks was %lu; set to the bitmap's %lu", h->free_blocks, zeros);
        h->free_blocks = zeros;
    }
    if (bad & 2) {
        fixed(c, "next_id was %lu; set to %lu", h->next_id, c->k.max_id + 1);
        h->next_id = c->k.max_id + 1;
    }
    if (bad & 4) {
        fixed(c, "file_count was %lu; set to %lu", h->file_count, c->k.files);
        h->file_count = c->k.files;
    }
    if (bad & 8) {
        fixed(c, "folder_count was %lu; set to %lu", h->folder_count, c->k.folders);
        h->folder_count = c->k.folders;
    }
}

static int write_both(struct oofs *v)
{
    int err = oofs_hdr_write(v, &v->hdr, 1);

    if (!err)
        err = oofs_barrier(v);
    if (!err)
        err = oofs_hdr_write(v, &v->hdr, 0);
    if (!err)
        err = oofs_barrier(v);
    return err;
}

/* The headers: the primary, then the alternate (or the alternate alone). */
static int check_headers(struct chk *c, uint8_t *fix_alt, uint32_t *primary_errors)
{
    struct oofs *v = c->k.v;
    struct oofs_check_result *r = c->k.r;
    const char *why;
    uint32_t alt_lba = 0, alt_errors;
    int perr, aerr;

    perr = v->dev->sectors > OOFS_HDR_SECTOR ? load_copy(v, OOFS_HDR_SECTOR, 0, &v->hdr, &why) : OOFS_EIO;
    if (perr == OOFS_EIO && v->dev->sectors > OOFS_HDR_SECTOR)
        return OOFS_EIO;
    if (perr)
        header_error(c, "primary", perr, why, &v->hdr);
    *primary_errors = r->errors;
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
            header_error(c, "alternate", aerr, why, &v->hdr);
        else if (!copies_agree(pb, v->sec))
            error(c, "the alternate header differs from the primary in a field they must share", 0, 0);
        alt_errors = r->errors - alt_errors;
        *fix_alt = (uint8_t)alt_errors;
        oofs_hdr_decode(pb, &v->hdr);
        return OOFS_OK;
    }
    aerr = oofs_hdr_find_alt(v, &v->hdr, &alt_lba);
    if (aerr == OOFS_EIO)
        return OOFS_EIO;
    if (aerr) {
        error(c, "no good copy of the volume header: nothing more can be checked", 0, 0);
        return perr == OOFS_EVERSION ? OOFS_EVERSION : OOFS_ENOTOOFS;
    }
    info(c, "the alternate header at sector %lu is good; reading the volume through it", alt_lba, 0);
    r->used_alternate = 1;
    return OOFS_OK;
}

int oofs_check(struct oofs *v, uint8_t flags, oofs_report_fn report, void *report_user,
               struct oofs_check_result *r)
{
    struct chk c;
    uint32_t zeros, primary_errors = 0, was;
    uint8_t fix_alt = 0, bad, repair = flags & OOFS_CHK_REPAIR;
    int err;

    memset(&c, 0, sizeof c);
    c.k.v = v;
    c.k.report = report;
    c.k.user = report_user;
    c.k.r = r;
    memset(r, 0, sizeof *r);
    if (v->mounted)
        return OOFS_EBUSY;
    if (!v->node || !v->node2 || v->node_size < 2 * OOFS_HDR_SIZE)
        return OOFS_EINVAL;

    err = check_headers(&c, &fix_alt, &primary_errors);
    if (err == OOFS_ENOTOOFS)
        return OOFS_OK;                 /* reported: no header to go on */
    if (err)
        return err;
    if (v->node_size < (1UL << v->hdr.node_shift))
        return OOFS_EINVAL;
    if (v->hdr.volume_flags & OOFS_VF_LOCKED)
        info(&c, "the volume is LOCKED", 0, 0);

    /* The trees, then the bitmap and the counts. */
    err = check_tree(&c, OOFS_TREE_EXTENTS);
    if (!err)
        err = check_tree(&c, OOFS_TREE_CATALOG);
    if (!err)
        err = check_bitmap(&c, &zeros);
    if (err)
        return err;

    if (r->used_alternate) {
        /* Point 23: the primary is restored from the alternate once the catalog has been read, so that next_id
         * passes every ID on the volume; the alternate's counters may lag, and are recounted. */
        bad = check_counts(&c, zeros, 1);
        if (repair && c.k.cat_walked) {
            set_counts(&c, zeros, bad);
            v->hdr.change++;
            err = oofs_hdr_write(v, &v->hdr, 0);
            if (!err)
                err = oofs_barrier(v);
            if (err)
                return err;
            r->errors -= primary_errors;
            fixed(&c, "the primary header restored from the alternate", 0, 0);
            r->used_alternate = 0;
        } else if (c.k.cat_walked) {
            info(&c, "-y restores the primary from the alternate (its counters recounted)", 0, 0);
        } else {
            info(&c, "the primary can't be restored until the catalog can be read", 0, 0);
        }
    } else {
        bad = check_counts(&c, zeros, repair);
        if (repair && bad) {
            set_counts(&c, zeros, bad);
            err = oofs_hdr_write(v, &v->hdr, 0);
            if (!err)
                err = oofs_barrier(v);
            if (err)
                return err;
        }
        if (fix_alt && repair) {
            err = oofs_hdr_write(v, &v->hdr, 1);
            if (!err)
                err = oofs_barrier(v);
            if (err)
                return err;
            r->errors -= fix_alt;
            fixed(&c, "the alternate header rewritten from the primary", 0, 0);
        }
    }

    /* Point 24: CLEAN, DAMAGED and checked, only once the whole volume is checked and nothing is left wrong. */
    if (repair && r->errors == 0 && !r->used_alternate) {
        was = v->hdr.volume_flags;
        v->hdr.volume_flags = (uint16_t)((v->hdr.volume_flags | OOFS_VF_CLEAN) & ~OOFS_VF_DAMAGED);
        v->hdr.checked = oofs_now(v);
        err = write_both(v);
        if (err)
            return err;
        if (!(was & OOFS_VF_CLEAN))
            fixed(&c, "CLEAN set: the volume is consistent", 0, 0);
        if (was & OOFS_VF_DAMAGED)
            fixed(&c, "DAMAGED cleared: the volume is consistent", 0, 0);
    } else {
        if (v->hdr.volume_flags & OOFS_VF_DAMAGED)
            error(&c, "the volume is marked DAMAGED", 0, 0);
        if (!(v->hdr.volume_flags & OOFS_VF_CLEAN))
            error(&c, "the volume wasn't cleanly unmounted (CLEAN is clear)", 0, 0);
    }
    return OOFS_OK;
}
