/* file.c: files (spec/format.md, "Extents and streams", "Dates"): open by ID, read, write and truncate a stream,
 * and free a removed record's streams.
 *
 * A handle is the caller's, and holds only the ID and the fork: each call finds the record again through its
 * thread (two catalog searches; a read, only if it isn't among the files remembered: v->kept), takes the stream's
 * length and first extents from it, and writes them back when they change, in place (the record's length never
 * changes). A stream has no holes in version 0: a write past the
 * end, or a truncate that grows, writes zeros over the gap; the rest of a new last block past the length is
 * written as 0 too. Shrinking leaves the bytes past the new length as they were: they are undefined, and nothing
 * reads them (point 33). */
#include <string.h>
#include "oofs_int.h"

#define R_KIND      0
#define R_FLAGS     2
#define R_MODIFIED  20
#define R_ACCESSED  24
#define R_ATTRLEN   28
#define R_ATTREXT   32
#define R_DATALEN   72
#define R_DATAEXT   76
#define F_ARCHIVED  0x0020u

#define DAY         86400UL

static uint16_t len_at(uint8_t fork)
{
    return fork == OOFS_FORK_ATTR ? R_ATTRLEN : R_DATALEN;
}

static uint16_t ext_at(uint8_t fork)
{
    return fork == OOFS_FORK_ATTR ? R_ATTREXT : R_DATAEXT;
}

static uint8_t slots_of(uint8_t fork)
{
    return fork == OOFS_FORK_ATTR ? 1 : 3;
}

/* f's stream from its record: s, with its extents in v->slots, and its length. */
int oofs_file_load(struct oofs *v, const struct oofs_file *f, struct oofs_stream *s, uint32_t *length)
{
    uint8_t *r, *d, i;
    int err = oofs_cat_find(v, f->id, &r, &d);

    if (err)
        return err;
    if (f->fork == OOFS_FORK_DATA && oofs_get16le(d + R_KIND) != OOFS_KIND_FILE)
        return OOFS_EISDIR;
    *length = oofs_get32le(d + len_at(f->fork));
    s->id = f->id;
    s->fork = f->fork;
    s->nslots = slots_of(f->fork);
    s->slot = v->slots;
    for (i = 0; i < s->nslots; i++) {
        v->slots[i].start = oofs_get32le(d + ext_at(f->fork) + 8 * i);
        v->slots[i].count = oofs_get32le(d + ext_at(f->fork) + 8 * i + 4);
    }
    s->blocks = oofs_len_blocks(v, *length);
    return OOFS_OK;
}

/* The stream changed: its length and extents back in the record, the modification date (the data's), ARCHIVED
 * cleared (and the flags in clear), and the parent folder's and the volume's change counters up (format.md,
 * "Change counters", point 37). */
int oofs_file_store(struct oofs *v, const struct oofs_file *f, const struct oofs_stream *s, uint32_t length,
                    uint16_t clear)
{
    uint32_t now = oofs_now(v), parent;
    uint8_t *r, *d, i;
    int err = oofs_cat_find(v, f->id, &r, &d);

    if (err)
        return err;
    parent = oofs_get32le(r);
    oofs_put32le(d + len_at(f->fork), length);
    for (i = 0; i < s->nslots; i++) {
        oofs_put32le(d + ext_at(f->fork) + 8 * i, s->slot[i].start);
        oofs_put32le(d + ext_at(f->fork) + 8 * i + 4, s->slot[i].count);
    }
    if (f->fork == OOFS_FORK_DATA)
        oofs_put32le(d + R_MODIFIED, now);
    oofs_put16le(d + R_FLAGS, (uint16_t)(oofs_get16le(d + R_FLAGS) & ~(F_ARCHIVED | clear)));
    err = oofs_node_write(v, &v->cat, v->path[0].node, v->node);
    if (!err && parent)
        err = oofs_cat_bump(v, parent);
    if (err)
        return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
    v->hdr.change++;
    v->hdr.modified = now;
    v->hdr_dirty = 1;
    return OOFS_OK;
}

/* The relatime rule (format.md, point 1): an access date is written only when it is older than the modification date
 * or more than a day old, and never on a noatime or read-only mount. It is written as the later of now and the
 * modification date, so that a clock behind a file's dates doesn't make every read a write. */
static int atime_old(uint32_t was, uint32_t modified, uint32_t now)
{
    uint32_t sn, sw;

    if (was < modified)
        return 1;
    sn = oofs_date_secs(now);
    sw = oofs_date_secs(was);
    return sn > sw && sn - sw > DAY;
}

static int accessed(struct oofs *v, const struct oofs_file *f)
{
    uint32_t now, modified;
    uint8_t *r, *d;
    int err;

    if (v->mounted != 2 || (v->mflags & OOFS_MOUNT_NOATIME) || f->fork != OOFS_FORK_DATA)
        return OOFS_OK;
    now = oofs_now(v);
    if (!now)
        return OOFS_OK;
    err = oofs_cat_find(v, f->id, &r, &d);
    if (err)
        return err;
    modified = oofs_get32le(d + R_MODIFIED);
    if (!atime_old(oofs_get32le(d + R_ACCESSED), modified, now))
        return OOFS_OK;
    oofs_put32le(d + R_ACCESSED, now < modified ? modified : now);  /* a clock behind it: no write on every read */
    return oofs_node_write(v, &v->cat, v->path[0].node, v->node);
}

static int accessed_tx(struct oofs *v, const struct oofs_file *f)
{
    int err;

    if (v->mounted != 2 || (v->mflags & OOFS_MOUNT_NOATIME) || f->fork != OOFS_FORK_DATA)
        return OOFS_OK;
    OOFS_TX(v, err, accessed(v, f), err == 0);
    return err;
}

/* f's entry in v->kept, or 0. */
static struct oofs_kept *kept(struct oofs *v, const struct oofs_file *f)
{
    uint8_t i;

    if (f->id != OOFS_ID_NONE && OOFS_REMEMBER(v))
        for (i = 0; i < OOFS_KEPT; i++)
            if (v->kept[i].id == f->id && v->kept[i].fork == f->fork)
                return &v->kept[i];
    return 0;
}

/* f, just loaded (its record in v->node, at v->path[0]), remembered in place of the oldest: its entry, or 0 if
 * nothing may be. */
static struct oofs_kept *keep(struct oofs *v, const struct oofs_file *f, const struct oofs_stream *s, uint32_t length)
{
    struct oofs_kept *k = &v->kept[v->kept_next];
    const uint8_t *d;

    if (!OOFS_REMEMBER(v))
        return 0;
    if (++v->kept_next == OOFS_KEPT)
        v->kept_next = 0;
    d = oofs_nd_rec(v->node, OOFS_NSIZE(v), v->path[0].idx);
    d += oofs_key_size(&v->cat, d);
    k->id = f->id;
    k->fork = f->fork;
    k->length = length;
    k->modified = oofs_get32le(d + R_MODIFIED);
    k->accessed = oofs_get32le(d + R_ACCESSED);
    k->now = 0;
    memset(k->e, 0, sizeof k->e);
    memcpy(k->e, s->slot, s->nslots * sizeof k->e[0]);
    return k;
}

/* 1 if k's file's access date is good now, by what is remembered of it. */
static int kept_fresh(struct oofs *v, struct oofs_kept *k)
{
    uint32_t now;

    if (v->mounted != 2 || (v->mflags & OOFS_MOUNT_NOATIME) || k->fork != OOFS_FORK_DATA)
        return 1;
    now = oofs_now(v);
    if (now && now != k->now && atime_old(k->accessed, k->modified, now))
        return 0;
    k->now = now;
    return 1;
}

static int writable(struct oofs *v)
{
    if (!v->mounted)
        return OOFS_EBUSY;
    return v->mounted == 2 ? OOFS_OK : OOFS_EROFS;
}

int oofs_open_fork(struct oofs *v, uint32_t id, uint8_t fork, struct oofs_file *f)
{
    struct oofs_stream s;

    if (!v->mounted)
        return OOFS_EBUSY;
    if (fork > OOFS_FORK_ATTR)
        return OOFS_EINVAL;
    f->id = id;
    f->fork = fork;
    f->length = 0;
    return oofs_file_load(v, f, &s, &f->length);
}

int oofs_open(struct oofs *v, uint32_t id, struct oofs_file *f)
{
    return oofs_open_fork(v, id, OOFS_FORK_DATA, f);
}

int oofs_read(struct oofs *v, struct oofs_file *f, uint32_t off, void *buf, uint32_t len, uint32_t *got)
{
    struct oofs_stream s;
    struct oofs_kept *k;
    uint32_t length, n = 0;
    int err;

    *got = 0;
    if (!v->mounted)
        return OOFS_EBUSY;
    k = kept(v, f);
    if (k) {
        length = k->length;
        s.id = f->id;
        s.fork = f->fork;
        s.nslots = slots_of(f->fork);
        s.slot = k->e;
        s.blocks = oofs_len_blocks(v, length);
    } else {
        err = oofs_file_load(v, f, &s, &length);
        if (err)
            return err;
        k = keep(v, f, &s, length);
    }
    f->length = length;
    if (off < length)
        n = len < length - off ? len : length - off;
    if (n) {
        err = oofs_stream_io(v, &s, off, n, buf, OOFS_IO_READ, 0);
        if (err)
            return err;
    }
    *got = n;
    return k && kept_fresh(v, k) ? OOFS_OK : accessed_tx(v, f);
}

/* Zeros over the rest of the stream's last block, past length, when that block is new (index >= old blocks). */
int oofs_file_zero_tail(struct oofs *v, const struct oofs_stream *s, uint32_t length, uint32_t old)
{
    uint32_t B = 1UL << v->hdr.block_shift, in = length & (B - 1), from;

    if (!in || s->blocks <= old)
        return OOFS_OK;
    from = (in + OOFS_SECTOR - 1) & ~(uint32_t)(OOFS_SECTOR - 1);      /* the partial sector is the writer's */
    if (from >= B)
        return OOFS_OK;
    return oofs_stream_io(v, s, length - in + from, B - from, 0, OOFS_IO_ZERO, length);
}

/* Before a write brings bytes inside a stream's length, a committed transaction that shrank a stream or freed
 * blocks is made durable: else the bytes, written in place, could land in what a crash gives back to the stream
 * that had them (the shrink lost), or to another file (the free lost). log.c sets freed at such a commit. */
static int settle_freed(struct oofs *v)
{
    return v->freed ? oofs_barrier(v) : OOFS_OK;
}

static int write_body(struct oofs *v, struct oofs_file *f, uint32_t off, const void *buf, uint32_t len,
                      uint32_t *done)
{
    struct oofs_stream s;
    uint32_t length, end, old, nlen, lim;
    int err, full = 0;

    *done = 0;
    err = writable(v);
    if (err)
        return err;
    if (len == 0)
        return OOFS_OK;
    if (len > OOFS_LENGTH_MAX - off)
        return OOFS_EFBIG;
    end = off + len;
    err = oofs_file_load(v, f, &s, &length);
    if (err)
        return err;
    old = s.blocks;
    nlen = length;
    if (end > length) {
        v->fresh = 1;                   /* bytes the record brings inside the length: on the disk before it */
        err = settle_freed(v);
        if (err)
            return err;
        err = oofs_stream_grow(v, &s, oofs_len_blocks(v, end));
        if (err == OOFS_ENOSPC && (s.blocks << v->hdr.block_shift) > off
            && (s.blocks << v->hdr.block_shift) > length) {
            end = s.blocks << v->hdr.block_shift;   /* what fits: to its last block's end, the file consistent */
            full = 1;
            err = OOFS_OK;
        } else if (err) {
            oofs_stream_trim(v, &s, old);
            return err;
        }
        if (off > length)
            err = oofs_stream_io(v, &s, length, off - length, 0, OOFS_IO_ZERO, end);
        if (err)
            return err;
        nlen = end;
    }
    /* Bytes past the new length are zeroed in a sector written in part only in a block new to the stream: in one
     * it had, they may still be inside the length a crash goes back to (F6: the bytes are written before the
     * transaction that shortened the file is durable) */
    lim = old << v->hdr.block_shift;
    err = oofs_stream_io(v, &s, off, end - off, (uint8_t *)buf, OOFS_IO_WRITE, nlen > lim ? nlen : lim);
    if (!err)
        err = oofs_file_zero_tail(v, &s, nlen, old);
    if (!err)
        err = oofs_file_store(v, f, &s, nlen, 0);
    if (err)
        return err;
    f->length = nlen;
    *done = end - off;
    return full ? OOFS_ENOSPC : OOFS_OK;
}

static int truncate_body(struct oofs *v, struct oofs_file *f, uint32_t length)
{
    struct oofs_stream s;
    uint32_t was, old;
    int err = writable(v);

    if (err)
        return err;
    err = oofs_file_load(v, f, &s, &was);
    if (err)
        return err;
    f->length = was;
    if (length == was)
        return OOFS_OK;
    old = s.blocks;
    if (length < was) {
        v->tx_freed = 1;                /* bytes past the new length: written again only once this is durable */
        err = oofs_stream_trim(v, &s, oofs_len_blocks(v, length));
    } else {
        v->fresh = 1;
        err = settle_freed(v);
        if (!err)
            err = oofs_stream_grow(v, &s, oofs_len_blocks(v, length));
        if (err) {
            oofs_stream_trim(v, &s, old);
            return err;
        }
        err = oofs_stream_io(v, &s, was, length - was, 0, OOFS_IO_ZERO, length);
        if (!err)
            err = oofs_file_zero_tail(v, &s, length, old);
    }
    if (!err)
        err = oofs_file_store(v, f, &s, length, 0);
    if (!err)
        f->length = length;
    return err;
}

/* Each a transaction (log.c): a write that fills the volume keeps what it wrote. */
int oofs_write(struct oofs *v, struct oofs_file *f, uint32_t off, const void *buf, uint32_t len, uint32_t *done)
{
    uint32_t was = f->length;
    int err;

    OOFS_TX(v, err, write_body(v, f, off, buf, len, done), err == 0 || (err == OOFS_ENOSPC && *done));
    if (v->tx_undone) {
        *done = 0;
        f->length = was;
    }
    return err;
}

int oofs_truncate(struct oofs *v, struct oofs_file *f, uint32_t length)
{
    uint32_t was = f->length;
    int err;

    OOFS_TX(v, err, truncate_body(v, f, length), err == 0);
    if (v->tx_undone)
        f->length = was;
    return err;
}

int oofs_free_streams(struct oofs *v, uint32_t id, uint16_t kind, const uint8_t *d)
{
    struct oofs_stream s;
    struct oofs_extent a;
    uint32_t alen = oofs_get32le(d + R_ATTRLEN);
    uint8_t i;
    int err = OOFS_OK;

    a.start = oofs_get32le(d + R_ATTREXT);
    a.count = oofs_get32le(d + R_ATTREXT + 4);
    s.id = id;
    s.slot = v->slots;
    if (kind == OOFS_KIND_FILE) {
        for (i = 0; i < 3; i++) {
            v->slots[i].start = oofs_get32le(d + R_DATAEXT + 8 * i);
            v->slots[i].count = oofs_get32le(d + R_DATAEXT + 8 * i + 4);
        }
        s.fork = OOFS_FORK_DATA;
        s.nslots = 3;
        s.blocks = oofs_len_blocks(v, oofs_get32le(d + R_DATALEN));
        err = oofs_stream_trim(v, &s, 0);
    }
    if (!err && alen) {
        v->slots[0] = a;
        s.fork = OOFS_FORK_ATTR;
        s.nslots = 1;
        s.blocks = oofs_len_blocks(v, alen);
        err = oofs_stream_trim(v, &s, 0);
    }
    return err;
}
