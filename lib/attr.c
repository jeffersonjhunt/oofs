/* attr.c: the attribute stream's items (spec/format.md, "The attribute stream"; points 40 and 43): get, list, set
 * and remove an item, by its four-byte tag.
 *
 * The stream is an 8-byte header ("OOAT", version 0, the items' count) and the items, each its tag, its value's
 * length and the value, padded to an even length, in ascending order of the tags' bytes; it ends exactly after the
 * last item. Every call reads the item headers of the whole stream (scan) and refuses one that breaks a rule, so
 * that no change is ever built on a damaged stream. A set or a remove writes the stream's new copy in a run of
 * blocks of its own (F6: copy on write, point 47), the items before and after the one it changes copied a node
 * buffer at a time through v->node2, then frees the old copy and writes the record once (oofs_file_store):
 * length, extent, ARCHIVED cleared and the counters moved, as for the data (point 37); all in one transaction, so
 * a crash leaves the old stream or the new. A full volume changes nothing. */
#include <string.h>
#include "oofs_int.h"

#define F_CUSTOM_ICON   0x0010u

static const uint8_t magic[4] = { 'O', 'O', 'A', 'T' };
static const uint8_t icon[4] = { 'I', 'C', 'O', 'N' };
static const uint8_t lowest[4] = { 0, 0, 0, 0 };   /* below every tag */

/* What a scan found: the stream's length and items; the item with the tag sought (found), and the first whose
 * tag is greater (next), each by its offset and its value's length. */
struct ascan {
    uint32_t length, count, items;
    uint32_t fpos, flen;
    uint32_t npos, nlen;
    uint8_t  ntag[4];
    uint8_t  found, next;
};

int oofs_attr_tag_ok(const uint8_t *tag)
{
    uint8_t i;

    if (tag[0] == ' ')
        return 0;
    for (i = 0; i < 4; i++)
        if (tag[i] < 0x20 || tag[i] > 0x7E)
            return 0;
    return 1;
}

static uint32_t item_size(uint32_t len)
{
    return OOFS_ATTR_HDR + len + (len & 1);
}

int oofs_attr_hdr_check(const uint8_t *b, uint32_t length, uint16_t *count)
{
    if (length < OOFS_ATTR_HDR + OOFS_ATTR_HDR || memcmp(b, magic, 4) || oofs_get16le(b + 4) != 0)
        return OOFS_ECORRUPT;
    *count = oofs_get16le(b + 6);
    return OOFS_OK;
}

int oofs_attr_item_check(const uint8_t *b, const uint8_t *prev, uint32_t pos, uint32_t length, uint32_t *len)
{
    uint32_t n;

    if (pos > length || length - pos < OOFS_ATTR_HDR)
        return OOFS_ECORRUPT;
    n = oofs_get32le(b + 4);
    if (!oofs_attr_tag_ok(b) || (prev && memcmp(b, prev, 4) <= 0) || n > OOFS_ATTR_MAX
        || item_size(n) > length - pos)
        return OOFS_ECORRUPT;
    *len = n;
    return OOFS_OK;
}

/* Read the stream's item headers, all of them, looking for key: OOFS_ECORRUPT if the stream breaks a rule. The
 * header's count is left in a->items for the caller to compare; strict (fsck's) also reads each pad byte. */
static OOFS_NOINLINE int scan_items(struct oofs *v, const struct oofs_stream *s, const uint8_t *key,
                                    struct ascan *a, uint8_t strict)
{
    uint8_t b[OOFS_ATTR_HDR], prev[4];
    uint32_t pos = OOFS_ATTR_HDR, len;
    uint16_t items;
    int err, c;

    a->count = 0;
    a->found = a->next = 0;
    a->npos = a->length;                /* where an item goes after the last */
    if (a->length == 0)
        return OOFS_OK;
    if (a->length < OOFS_ATTR_HDR + OOFS_ATTR_HDR)
        return OOFS_ECORRUPT;
    err = oofs_stream_io(v, s, 0, OOFS_ATTR_HDR, b, OOFS_IO_READ, 0);
    if (err)
        return err;
    err = oofs_attr_hdr_check(b, a->length, &items);
    if (err)
        return err;
    a->items = items;
    while (pos < a->length) {
        if (a->length - pos < OOFS_ATTR_HDR)
            return OOFS_ECORRUPT;
        err = oofs_stream_io(v, s, pos, OOFS_ATTR_HDR, b, OOFS_IO_READ, 0);
        if (err)
            return err;
        err = oofs_attr_item_check(b, a->count ? prev : 0, pos, a->length, &len);
        if (err)
            return err;
        if (strict && (len & 1)) {
            err = oofs_stream_io(v, s, pos + OOFS_ATTR_HDR + len, 1, b + 4, OOFS_IO_READ, 0);
            if (err)
                return err;
            if (b[4])
                return OOFS_ECORRUPT;
        }
        memcpy(prev, b, 4);
        c = memcmp(b, key, 4);
        if (c == 0) {
            a->found = 1;
            a->fpos = pos;
            a->flen = len;
        } else if (c > 0 && !a->next) {
            a->next = 1;
            a->npos = pos;
            a->nlen = len;
            memcpy(a->ntag, b, 4);
        }
        a->count++;
        pos += item_size(len);
    }
    return OOFS_OK;
}

static int scan(struct oofs *v, const struct oofs_stream *s, const uint8_t *key, struct ascan *a)
{
    int err = scan_items(v, s, key, a, 0);

    return !err && a->length && a->count != a->items ? OOFS_ECORRUPT : err;
}

/* id's attribute stream in s, and its items scanned for key. */
static int open_scan(struct oofs *v, uint32_t id, const uint8_t *key, struct oofs_file *f, struct oofs_stream *s,
                     struct ascan *a)
{
    int err;

    if (!v->mounted)
        return OOFS_EBUSY;
    f->id = id;
    f->fork = OOFS_FORK_ATTR;
    err = oofs_file_load(v, f, s, &a->length);
    if (err)
        return err;
    f->length = a->length;
    return scan(v, s, key, a);
}

int oofs_attr_get(struct oofs *v, uint32_t id, const uint8_t *tag, void *buf, uint32_t cap, uint32_t *len)
{
    struct oofs_file f;
    struct oofs_stream s;
    struct ascan a;
    int err;

    *len = 0;
    if (!oofs_attr_tag_ok(tag))
        return OOFS_EINVAL;
    err = open_scan(v, id, tag, &f, &s, &a);
    if (err)
        return err;
    if (!a.found)
        return OOFS_ENOENT;
    *len = a.flen;
    if (!buf || !a.flen)
        return OOFS_OK;
    if (cap < a.flen)
        return OOFS_ERANGE;
    return oofs_stream_io(v, &s, a.fpos + OOFS_ATTR_HDR, a.flen, buf, OOFS_IO_READ, 0);
}

int oofs_attr_next(struct oofs *v, uint32_t id, const uint8_t *after, uint8_t *tag, uint32_t *len)
{
    struct oofs_file f;
    struct oofs_stream s;
    struct ascan a;
    int err = open_scan(v, id, after ? after : lowest, &f, &s, &a);

    if (err)
        return err;
    if (!a.next)
        return OOFS_ENOENT;
    memcpy(tag, a.ntag, 4);
    *len = a.nlen;
    return OOFS_OK;
}

/* Copy n bytes of stream a from from to stream b at to, a node buffer at a time; b's bytes past limit in a sector
 * written in part become 0. */
static OOFS_NOINLINE int copy(struct oofs *v, const struct oofs_stream *a, uint32_t from, const struct oofs_stream *b,
                              uint32_t to, uint32_t n, uint32_t limit)
{
    uint32_t ch = v->node_size, c, done = 0;
    int err;

    while (done < n) {
        c = n - done < ch ? n - done : ch;
        err = oofs_stream_io(v, a, from + done, c, v->node2, OOFS_IO_READ, 0);
        if (!err)
            err = oofs_stream_io(v, b, to + done, c, v->node2, OOFS_IO_WRITE, limit);
        if (err)
            return err;
        done += c;
    }
    return OOFS_OK;
}

/* The stream's header: the magic, version 0 and count items. */
static int put_header(struct oofs *v, const struct oofs_stream *s, uint32_t count, uint32_t limit)
{
    uint8_t b[OOFS_ATTR_HDR];

    memcpy(b, magic, 4);
    oofs_put16le(b + 4, 0);
    oofs_put16le(b + 6, (uint16_t)count);
    return oofs_stream_io(v, s, 0, OOFS_ATTR_HDR, b, OOFS_IO_WRITE, limit);
}

/* Item tag's header, value and pad at pos. */
static OOFS_NOINLINE int put_item(struct oofs *v, const struct oofs_stream *s, uint32_t pos, const uint8_t *tag,
                                  const void *buf, uint32_t len, uint32_t limit)
{
    uint8_t b[OOFS_ATTR_HDR];
    int err;

    memcpy(b, tag, 4);
    oofs_put32le(b + 4, len);
    err = oofs_stream_io(v, s, pos, OOFS_ATTR_HDR, b, OOFS_IO_WRITE, limit);
    if (!err && len)
        err = oofs_stream_io(v, s, pos + OOFS_ATTR_HDR, len, (uint8_t *)buf, OOFS_IO_WRITE, limit);
    if (!err && (len & 1)) {
        b[0] = 0;
        err = oofs_stream_io(v, s, pos + OOFS_ATTR_HDR + len, 1, b, OOFS_IO_WRITE, limit);
    }
    return err;
}

static int writable(struct oofs *v)
{
    if (!v->mounted)
        return OOFS_EBUSY;
    return v->mounted == 2 ? OOFS_OK : OOFS_EROFS;
}

/* The stream s (scanned into a) rewritten as a new copy in blocks of its own: its header counting count items, its
 * bytes before at, the item tag (none for a removal), and its bytes from at + osz on; then the old copy freed and
 * the record written (the flags in clear cleared). The new copy is one run of blocks, so that it needs no
 * overflow records while the old one's are still there: OOFS_ENOSPC, changing nothing, if the volume has none
 * that long. A crash leaves the old copy or the new, never a stream half moved (point 47). */
static OOFS_NOINLINE int rewrite(struct oofs *v, const struct oofs_file *f, struct oofs_stream *s,
                                 const struct ascan *a, uint32_t at, uint32_t osz, uint32_t count,
                                 const uint8_t *tag, const void *buf, uint32_t len, uint16_t clear)
{
    struct oofs_stream ns;
    uint32_t nsz = tag ? item_size(len) : 0, nlen, nb, start, got, tail;
    int err = OOFS_OK;

    nlen = (a->length ? a->length : OOFS_ATTR_HDR) - osz + nsz;
    if (nlen == OOFS_ATTR_HDR)
        nlen = 0;                       /* no item left: no stream */
    tail = a->length ? a->length - (at + osz) : 0;
    ns.id = f->id;
    ns.fork = OOFS_FORK_ATTR;
    ns.nslots = 1;
    ns.slot = &v->slots[1];
    ns.slot[0].start = ns.slot[0].count = 0;
    ns.blocks = 0;
    if (nlen) {
        nb = oofs_len_blocks(v, nlen);
        if (v->freed)
            err = oofs_barrier(v);      /* blocks freed but not yet durably: log.c */
        if (!err)
            err = oofs_bm_alloc(v, s->slot[0].start, nb, nb, &start, &got);
        if (err)
            return err;
        v->fresh = 1;
        ns.slot[0].start = start;
        ns.slot[0].count = nb;
        ns.blocks = nb;
        err = put_header(v, &ns, count, nlen);
        if (!err && at > OOFS_ATTR_HDR)
            err = copy(v, s, OOFS_ATTR_HDR, &ns, OOFS_ATTR_HDR, at - OOFS_ATTR_HDR, nlen);
        if (!err && tag)
            err = put_item(v, &ns, at, tag, buf, len, nlen);
        if (!err && tail)
            err = copy(v, s, at + osz, &ns, at + nsz, tail, nlen);
        if (!err)
            err = oofs_file_zero_tail(v, &ns, nlen, 0);
        if (err)
            return err;
    }
    err = oofs_stream_trim(v, s, 0);
    if (!err)
        err = oofs_file_store(v, f, &ns, nlen, clear);
    return err == OOFS_ENOENT ? OOFS_ECORRUPT : err;
}

static int set_body(struct oofs *v, uint32_t id, const uint8_t *tag, const void *buf, uint32_t len)
{
    struct oofs_file f;
    struct oofs_stream s;
    struct ascan a;
    uint32_t osz = 0, nsz, at, count;
    int err = writable(v);

    if (err)
        return err;
    if (!oofs_attr_tag_ok(tag))
        return OOFS_EINVAL;
    if (len > OOFS_ATTR_MAX)
        return OOFS_EFBIG;
    err = open_scan(v, id, tag, &f, &s, &a);
    if (err)
        return err;
    nsz = item_size(len);
    if (a.found) {
        at = a.fpos;
        osz = item_size(a.flen);
        count = a.count;
    } else {
        if (a.count >= OOFS_ATTR_ITEMS_MAX)
            return OOFS_ENOSPC;
        at = a.length ? a.npos : OOFS_ATTR_HDR;
        count = a.count + 1;
    }
    if (nsz > osz && nsz - osz > OOFS_LENGTH_MAX - OOFS_ATTR_HDR - a.length)
        return OOFS_EFBIG;
    return rewrite(v, &f, &s, &a, at, osz, count, tag, buf, len, 0);
}

static int remove_body(struct oofs *v, uint32_t id, const uint8_t *tag)
{
    struct oofs_file f;
    struct oofs_stream s;
    struct ascan a;
    int err = writable(v);

    if (err)
        return err;
    if (!oofs_attr_tag_ok(tag))
        return OOFS_EINVAL;
    err = open_scan(v, id, tag, &f, &s, &a);
    if (err)
        return err;
    if (!a.found)
        return OOFS_ENOENT;
    return rewrite(v, &f, &s, &a, a.fpos, item_size(a.flen), a.count - 1, 0, 0, 0,
                   memcmp(tag, icon, 4) ? 0 : F_CUSTOM_ICON);
}

/* Each a transaction (log.c) */
int oofs_attr_set(struct oofs *v, uint32_t id, const uint8_t *tag, const void *buf, uint32_t len)
{
    int err;

    OOFS_TX(v, err, set_body(v, id, tag, buf, len), err == 0);
    return err;
}

int oofs_attr_remove(struct oofs *v, uint32_t id, const uint8_t *tag)
{
    int err;

    OOFS_TX(v, err, remove_body(v, id, tag), err == 0);
    return err;
}

/* ---- fsck (check.c): every record's attribute stream and the flags that depend on it ---- */

/* The stream of the record whose fields are at d, scanned for ICON: 0, 1 for a count to mend (all else sound), or
 * OOFS_ECORRUPT, OOFS_EIO. */
static OOFS_NOINLINE int chk_one(struct oofs *v, uint32_t id, const uint8_t *d, struct oofs_stream *s,
                                 struct ascan *a)
{
    int err;

    s->id = id;
    s->fork = OOFS_FORK_ATTR;
    s->nslots = 1;
    s->slot = v->slots;
    v->slots[0].start = oofs_get32le(d + 32);
    v->slots[0].count = oofs_get32le(d + 36);
    a->length = oofs_get32le(d + 28);
    s->blocks = oofs_len_blocks(v, a->length);
    err = scan_items(v, s, icon, a, 1);
    if (err)
        return err;
    return a->length && a->count != a->items ? 1 : OOFS_OK;
}

int oofs_chk_attrs(struct oofs_chk *c)
{
    struct oofs *v = c->v;
    struct oofs_stream s;
    struct ascan a;
    uint16_t N = OOFS_NSIZE(v), i, n, K, flags;
    uint32_t k = v->cat.first_leaf, steps = 0, id;
    uint8_t *r, *d, dirty, b[2];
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
            if ((oofs_get16le(d) != OOFS_KIND_FOLDER && oofs_get16le(d) != OOFS_KIND_FILE)
                || oofs_nd_len(v->node, N, i) < K + 100)
                continue;
            id = oofs_get32le(d + 4);
            flags = oofs_get16le(d + 2);
            if (c->repair && ((flags & ~OOFS_FL_KNOWN)
                              || (oofs_get16le(d) == OOFS_KIND_FILE && (flags & OOFS_FL_BUNDLE)))) {
                /* the walk noted them: a reserved bit, BUNDLE on a file */
                flags &= oofs_get16le(d) == OOFS_KIND_FILE ? OOFS_FL_KNOWN & ~OOFS_FL_BUNDLE : OOFS_FL_KNOWN;
                oofs_put16le(d + 2, flags);
                dirty = 1;
                oofs_chk_fixed(c, "the record for %lu: flags that can't be cleared (now %lu)", id, flags);
            }
            err = chk_one(v, id, d, &s, &a);
            if (err == 1) {
                if (c->repair) {
                    oofs_put16le(b, (uint16_t)a.count);
                    err = oofs_stream_io(v, &s, 6, 2, b, OOFS_IO_WRITE, a.length);
                    if (err)
                        return err;
                    oofs_chk_fixed(c, "the attribute stream of %lu: its count of items set to %lu", id, a.count);
                } else {
                    oofs_chk_error(c, "the attribute stream of %lu counts %lu items, not what it holds", id,
                                   a.items);
                }
            } else if (err == OOFS_ECORRUPT) {
                if (c->repair) {
                    /* unreadable to every driver: dropped, its blocks and overflow records then nobody's,
                     * which the passes after free (point 45) */
                    memset(d + 28, 0, 12);
                    dirty = 1;
                    oofs_chk_fixed(c, "the attribute stream of %lu breaks the format's rules: dropped (%lu bytes)",
                                   id, a.length);
                } else {
                    oofs_chk_error(c, "the attribute stream of %lu breaks the format's rules (%lu bytes)", id,
                                   a.length);
                }
                a.found = 0;
            } else if (err) {
                return err;
            }
            if ((flags & F_CUSTOM_ICON) && !a.found) {
                if (c->repair) {
                    oofs_put16le(d + 2, (uint16_t)(flags & ~F_CUSTOM_ICON));
                    dirty = 1;
                    oofs_chk_fixed(c, "%lu has CUSTOM_ICON with no ICON item: the flag cleared", id, 0);
                } else {
                    oofs_chk_error(c, "%lu has CUSTOM_ICON with no ICON item", id, 0);
                }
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
