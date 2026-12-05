/* check.c: what fsck.oofs checks: both headers, the trees (walk.c), every stream and overflow record and the
 * bitmap as exactly what is owned (own.c), the free count, the volume's counts and next_id, CLEAN and DAMAGED.
 *
 * What it repairs, when asked: the alternate header from a good primary; the free count, the file and folder
 * counts and next_id in the primary; the primary from a good alternate once the catalog has been read (point 23);
 * and, when the trees and streams are otherwise sound, folders' entries, overflow records no stream owns, and the
 * bitmap's bits (blocks nothing owns freed, owned blocks marked); and, once the whole volume is checked and nothing
 * is left wrong, CLEAN, DAMAGED and checked (point 24). The whole volume, from F3, is all of it but the log and an
 * attribute stream's items (point 35); from F5 the items too, and CUSTOM_ICON against them (point 45): a wrong
 * count set, a stream that breaks the format's rules dropped, CUSTOM_ICON with no ICON cleared. */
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

void oofs_chk_fixed(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b)
{
    c->r->fixed++;
    if (c->report)
        c->report(c->user, OOFS_CHK_FIXED, fmt, a, b);
}

#define fixed(c, f, a, b) oofs_chk_fixed(&(c)->k, f, a, b)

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
        if (h->version == 0)
            info(c, "version 0 was the draft before the format froze, and isn't read: copy the files off with an "
                    "oofs from before format-1, then make the volume again", 0, 0);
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

/* A tree: its header node, then the walk. */
static int check_tree(struct chk *c, uint8_t tree)
{
    struct oofs_tree *t = tree == OOFS_TREE_CATALOG ? &c->k.v->cat : &c->k.v->ext;
    const char *why = 0;
    int err = oofs_tree_load(c->k.v, tree, t, &why);

    if (err) {
        t->root = t->first_leaf = t->last_leaf = t->records = 0;
        t->depth = 0;
    }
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
    if (tree == OOFS_TREE_CATALOG && t->root == 0) {
        error(c, "the catalog is empty: it has no root folder", 0, 0);
        return OOFS_OK;
    }
    return oofs_walk_tree(&c->k, t);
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

/* The intent log (F6, point 46): found from the primary header as it stands. Its transactions are written to
 * their places with repair, as the next mount would; without, the volume is checked through them, as the next
 * mount will see it, and nothing is written. */
static int check_log(struct chk *c, uint8_t repair)
{
    struct oofs *v = c->k.v;
    int err;

    if (v->dev->sectors <= OOFS_HDR_SECTOR || oofs_hdr_read(v, OOFS_HDR_SECTOR, &v->hdr)
        || v->hdr.copy != 0 || oofs_hdr_check(&v->hdr, v->dev->sectors, 0))
        return OOFS_OK;                 /* the header's checks report it */
    oofs_log_setup(v);
    err = oofs_log_scan(v);
    if (err == OOFS_ECORRUPT) {
        /* a CRC that holds over homes no driver writes: not a crash's doing; the mount refuses it */
        error(c, "the intent log names a sector it can't: not replayed", 0, 0);
        if (repair) {
            err = oofs_log_reset(v);
            if (err)
                return err;
            fixed(c, "the intent log emptied, its transactions dropped", 0, 0);
        }
        oofs_log_off(v);
        return OOFS_OK;
    }
    if (err || !v->log_replayed)
        return err;
    if (!repair) {
        info(c, "the intent log holds %lu transactions: checked as the next mount replays them",
             v->log_replayed, 0);
        return OOFS_OK;
    }
    err = oofs_log_checkpoint(v);
    if (!err)
        fixed(c, "the intent log's %lu transactions written to their places", v->log_replayed, 0);
    return err;
}

static int check_body(struct oofs *v, uint8_t flags, oofs_report_fn report, void *report_user,
                      struct oofs_check_result *r)
{
    struct chk c;
    uint32_t zeros, primary_errors = 0, was;
    uint8_t fix_alt = 0, bad, repair = flags & OOFS_CHK_REPAIR, trusted;
    int err;

    memset(&c, 0, sizeof c);
    c.k.v = v;
    c.k.report = report;
    c.k.user = report_user;
    c.k.r = r;
    c.k.repair = repair;
    memset(r, 0, sizeof *r);
    oofs_xc_forget(v);
    memset(&v->cat, 0, sizeof v->cat);
    memset(&v->ext, 0, sizeof v->ext);
    if (v->mounted)
        return OOFS_EBUSY;
    if (!v->node || !v->node2 || v->node_size < 2 * OOFS_HDR_SIZE)
        return OOFS_EINVAL;

    err = check_log(&c, repair);
    if (err)
        return err;
    err = check_headers(&c, &fix_alt, &primary_errors);
    if (err == OOFS_ENOTOOFS)
        return OOFS_OK;                 /* reported: no header to go on */
    if (err)
        return err;
    if (v->node_size < (1UL << v->hdr.node_shift))
        return OOFS_EINVAL;
    if (v->hdr.volume_flags & OOFS_VF_LOCKED)
        info(&c, "the volume is LOCKED", 0, 0);

    /* The trees and the streams; the overflow records' owners; then the bitmap and the counts. Repairs past the
     * headers wait for a volume otherwise sound: trusted, no error found but in the alternate header. */
    err = check_tree(&c, OOFS_TREE_EXTENTS);
    if (!err)
        err = check_tree(&c, OOFS_TREE_CATALOG);
    if (err)
        return err;
    oofs_chk_stream(&c.k, OOFS_ID_CATALOG, 0, v->hdr.catalog_extents, OOFS_HDR_EXTENTS, v->hdr.catalog_length);
    /* The attribute streams' items and the flags that depend on them (F5), on a volume otherwise sound: a stream
     * -y drops leaves its blocks and overflow records to the passes after. */
    if (!r->used_alternate && r->errors == fix_alt) {
        err = oofs_chk_attrs(&c.k);
        if (err)
            return err;
    } else {
        info(&c, "the attribute streams' items are checked once the rest is sound", 0, 0);
        if (c.k.flags_bad)
            error(&c, "%lu records' flags can't be; left, with the volume's other errors", c.k.flags_bad, 0);
    }
    trusted = !r->used_alternate && r->errors == fix_alt;
    err = oofs_chk_overflow(&c.k, trusted);
    if (err)
        return err;
    if (c.k.entries_bad) {
        if (trusted && r->errors == fix_alt) {
            err = oofs_chk_mend_entries(&c.k);
            if (err)
                return err;
        } else {
            error(&c, "%lu of the folders' entries counts are wrong; left, with the volume's other errors",
                  c.k.entries_bad, 0);
        }
    }
    err = oofs_chk_bitmap(&c.k, trusted && r->errors == fix_alt, &zeros);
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

int oofs_check(struct oofs *v, uint8_t flags, oofs_report_fn report, void *report_user,
               struct oofs_check_result *r)
{
    int err;

    if (v->mounted)
        return OOFS_EBUSY;
    err = check_body(v, flags, report, report_user, r);
    oofs_log_off(v);
    return err;
}
