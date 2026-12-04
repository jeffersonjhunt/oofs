/* osg.c: OO-Single's pack and unpack over a volume (spec/single.md; tool.h). The format's pieces (the footer, the
 * metadata's fixed bytes, the attribute stream's rules) are the library's (lib/single.c, lib/attr.c); this is the
 * walk: a file's data or a folder's entries, its metadata and its footer written in order; and the reverse, a
 * folder's entries found from the end of its data, each by its own footer, as a ZIP's end record is.
 *
 * Unpacking is defensive: the whole file is checked first (osg_verify: every footer, length, CRC, name and
 * attribute stream, with nothing written), each entry is made under the folder made for the one above it by a
 * single checked name (never a path), and a failure after the check removes what was made. */
#define _POSIX_C_SOURCE 200809L
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tool.h"

static const uint8_t orphans[] = ".oofs-orphans";   /* oofs-fuse's own folder at the root (format.md, point 39) */

struct osg {
    struct oofs *v;
    uint8_t *buf;                   /* TOOL_CHUNK bytes */
    char *why;
    size_t whylen;
    /* pack: the CRC and length of the data of each entry open, by depth */
    const struct osg_out *out;
    uint32_t crc[TOOL_DEPTH + 1];
    uint64_t len[TOOL_DEPTH + 1];
    /* unpack */
    const struct osg_in *in;
    int dry;                        /* check only */
    uint32_t made;                  /* the top entry, once made: removed if what follows fails */
    uint32_t made_parent;
    uint16_t made_len;
    uint8_t  made_name[OOFS_NAME_MAX];
};

#if defined(__GNUC__)
static int fail(struct osg *o, int err, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#endif
/* Keep the first reason given, and return err. */
static int fail(struct osg *o, int err, const char *fmt, ...)
{
    va_list ap;

    if (o->why && !o->why[0]) {
        va_start(ap, fmt);
        vsnprintf(o->why, o->whylen, fmt, ap);
        va_end(ap);
    }
    return err;
}

/* ---- pack ---- */

/* Write n bytes, counted in the data of the entries open at depths 0 to upto - 1. */
static int emit(struct osg *o, const void *b, uint32_t n, int upto)
{
    int i;

    for (i = 0; i < upto; i++) {
        o->crc[i] = oofs_crc32c(o->crc[i], b, n);
        o->len[i] += n;
    }
    return o->out->put(o->out->user, b, n);
}

/* The metadata of e (named name, UTF-8) in a new buffer: its length in *mlen, or 0 (an error set). */
static uint8_t *meta_of(struct osg *o, const struct oofs_entry *e, const char *name, uint32_t *mlen, int *err)
{
    struct oofs_osg_meta m;
    struct oofs_file f;
    uint8_t tag[4];
    uint32_t vlen, got, n = (uint32_t)strlen(name), a = e->attr_length, size, at;
    uint8_t *b;

    /* the stream's items checked as every call checks them, so that a damaged one never travels */
    *err = oofs_attr_next(o->v, e->id, 0, tag, &vlen);
    if (*err == OOFS_ENOENT)
        a = 0;
    else if (*err) {
        fail(o, *err, "%s: its attribute stream can't be read: %s", name, oofs_strerror(*err));
        return 0;
    }
    memset(&m, 0, sizeof m);
    m.kind = e->kind;
    m.flags = e->flags;
    memcpy(m.type, e->type, 4);
    memcpy(m.creator, e->creator, 4);
    m.created = e->created;
    m.modified = e->modified;
    memcpy(m.finder, e->finder, 32);
    m.name_length = (uint16_t)n;
    m.attr_length = a;
    size = oofs_osg_meta_size(m.name_length, a);
    b = size ? calloc(1, size) : 0;
    if (!b) {
        *err = OOFS_EFBIG;
        fail(o, *err, "%s: its metadata past 4 GiB, or no memory for it", name);
        return 0;
    }
    oofs_osg_meta_encode(&m, b);
    memcpy(b + OOFS_OSG_FIXED, name, n);
    at = OOFS_OSG_FIXED + n + (n & 1);
    if (a) {
        *err = oofs_open_fork(o->v, e->id, OOFS_FORK_ATTR, &f);
        if (!*err)
            *err = oofs_read(o->v, &f, 0, b + at, a, &got);
        if (!*err && got != a)
            *err = OOFS_ECORRUPT;
        if (*err) {
            free(b);
            fail(o, *err, "%s: its attribute stream can't be read: %s", name, oofs_strerror(*err));
            return 0;
        }
    }
    *mlen = size;
    *err = OOFS_OK;
    return b;
}

static int pack_entry(struct osg *o, const struct oofs_entry *e, int d)
{
    struct oofs_osg_footer ft;
    struct oofs_entry c;
    struct oofs_file f;
    char name[OOFS_NAME_MAX * 2 + 1];
    uint8_t foot[OOFS_OSG_FOOTER], *meta;
    uint32_t off = 0, got, mlen;
    int err;

    if (d > TOOL_DEPTH)
        return fail(o, OOFS_EINVAL, "folders nested deeper than %d", TOOL_DEPTH);
    tool_entry_name(o->v, e, name);
    o->crc[d] = 0;
    o->len[d] = 0;
    if (e->kind == OOFS_KIND_FILE) {
        err = oofs_open(o->v, e->id, &f);
        while (!err && off < f.length) {
            err = oofs_read(o->v, &f, off, o->buf, TOOL_CHUNK, &got);
            if (!err && got == 0)
                err = OOFS_ECORRUPT;
            if (!err)
                err = emit(o, o->buf, got, d + 1);
            off += got;
        }
        if (err)
            return fail(o, err, "%s: its data: %s", name, oofs_strerror(err));
    } else {
        err = oofs_readdir(o->v, e->id, 0, &c);
        while (!err) {
            if (!(e->id == OOFS_ID_ROOT && c.name_length == sizeof orphans - 1
                  && !memcmp(c.name, orphans, c.name_length))) {
                err = pack_entry(o, &c, d + 1);
                if (err)
                    return err;
                if (o->len[d] > 0xFFFFFFFFUL)
                    return fail(o, OOFS_EFBIG, "%s: its entries pack to more than 4 GiB - 1 bytes", name);
            }
            err = oofs_readdir(o->v, e->id, &c, &c);
        }
        if (err != OOFS_ENOENT)
            return fail(o, err, "%s: its entries: %s", name, oofs_strerror(err));
    }
    meta = meta_of(o, e, name, &mlen, &err);
    if (!meta)
        return err;
    memset(&ft, 0, sizeof ft);
    ft.version = OOFS_OSG_VERSION;
    ft.flags = d ? OOFS_OSG_INNER : 0;
    ft.data_length = (uint32_t)o->len[d];
    ft.meta_length = mlen;
    ft.data_crc = o->crc[d];
    ft.meta_crc = oofs_crc32c(0, meta, mlen);
    oofs_osg_footer_encode(&ft, foot);
    err = emit(o, meta, mlen, d);
    free(meta);
    if (!err)
        err = emit(o, foot, OOFS_OSG_FOOTER, d);
    if (err)
        return fail(o, err, "%s: the OO-Single file can't be written: %s", name, oofs_strerror(err));
    return OOFS_OK;
}

int osg_pack(struct oofs *v, const struct oofs_entry *e, const struct osg_out *out, char *why, size_t whylen)
{
    struct osg o;
    int err;

    memset(&o, 0, sizeof o);
    o.v = v;
    o.out = out;
    o.why = why;
    o.whylen = whylen;
    if (why)
        why[0] = 0;
    o.buf = malloc(TOOL_CHUNK);
    if (!o.buf)
        return fail(&o, OOFS_EIO, "no memory");
    err = pack_entry(&o, e, 0);
    free(o.buf);
    return err;
}

/* ---- unpack ---- */

static int get(struct osg *o, uint64_t off, void *b, uint32_t n)
{
    int err = o->in->get(o->in->user, off, b, n);

    return err ? fail(o, err, "the OO-Single file can't be read: %s", oofs_strerror(err)) : OOFS_OK;
}

/* The footer of the entry that ends at end, after start: where the entry begins in *begin, its data's start
 * (start at most). */
static int footer(struct osg *o, uint64_t start, uint64_t end, struct oofs_osg_footer *f, uint64_t *begin)
{
    uint64_t total;
    uint8_t b[OOFS_OSG_FOOTER];
    int err;

    if (end - start < OOFS_OSG_FOOTER)
        return fail(o, OOFS_ECORRUPT, "damaged: %llu bytes, too short for an OO-Single footer",
                    (unsigned long long)(end - start));
    err = get(o, end - OOFS_OSG_FOOTER, b, OOFS_OSG_FOOTER);
    if (err)
        return err;
    err = oofs_osg_footer_decode(b, f);
    if (err == OOFS_ENOTOOFS)
        return fail(o, err, "not an OO-Single file, or one cut short (no OOSG footer at byte %llu)",
                    (unsigned long long)(end - OOFS_OSG_FOOTER));
    if (err == OOFS_EVERSION)
        return fail(o, err, "OO-Single version %u: this tool reads version %d only", f->version, OOFS_OSG_VERSION);
    if (err)
        return fail(o, err, "damaged: the footer at byte %llu fails its check",
                    (unsigned long long)(end - OOFS_OSG_FOOTER));
    total = (uint64_t)f->data_length + f->meta_length + OOFS_OSG_FOOTER;
    if (total > end - start)
        return fail(o, OOFS_ECORRUPT, "damaged: the footer at byte %llu gives lengths past its start",
                    (unsigned long long)(end - OOFS_OSG_FOOTER));
    *begin = end - total;
    return OOFS_OK;
}

/* The CRC-32C of n bytes at off. */
static int crc_of(struct osg *o, uint64_t off, uint64_t n, uint32_t *crc)
{
    uint32_t c;
    int err;

    *crc = 0;
    while (n) {
        c = n < TOOL_CHUNK ? (uint32_t)n : TOOL_CHUNK;
        err = get(o, off, o->buf, c);
        if (err)
            return err;
        *crc = oofs_crc32c(*crc, o->buf, c);
        off += c;
        n -= c;
    }
    return OOFS_OK;
}

/* The metadata's name, pad and attribute stream, after the fixed bytes (decoded into m): the name as a volume
 * name in name. */
static int meta_rest(struct osg *o, const uint8_t *b, const struct oofs_osg_meta *m, uint8_t *name, uint16_t *nlen)
{
    char u[OOFS_OSG_NAME_MAX + 1];
    const uint8_t *s;
    uint8_t prev[4];
    uint32_t pos, len, items = 0;
    uint16_t count;
    int r, has_icon = 0;

    memcpy(u, b + OOFS_OSG_FIXED, m->name_length);
    u[m->name_length] = 0;
    if (memchr(u, 0, m->name_length) || (r = tool_name_in(u, name)) < 0)
        return fail(o, OOFS_ECORRUPT, "damaged: a name no volume can hold (\"%.80s\")", u);
    *nlen = (uint16_t)r;
    if ((m->name_length & 1) && b[OOFS_OSG_FIXED + m->name_length])
        return fail(o, OOFS_ECORRUPT, "damaged: %s: the name's pad isn't 0", u);
    if (!m->attr_length)
        return m->flags & OOFS_FL_CUSTOM_ICON
                   ? fail(o, OOFS_ECORRUPT, "damaged: %s: CUSTOM_ICON with no ICON item", u) : OOFS_OK;
    s = b + OOFS_OSG_FIXED + m->name_length + (m->name_length & 1);
    if (oofs_attr_hdr_check(s, m->attr_length, &count))
        return fail(o, OOFS_ECORRUPT, "damaged: %s: its attribute stream's header", u);
    for (pos = OOFS_ATTR_HDR; pos < m->attr_length; pos += OOFS_ATTR_HDR + len + (len & 1)) {
        if (oofs_attr_item_check(s + pos, items ? prev : 0, pos, m->attr_length, &len))
            return fail(o, OOFS_ECORRUPT, "damaged: %s: its attribute stream's item at byte %lu", u, (unsigned long)pos);
        if ((len & 1) && s[pos + OOFS_ATTR_HDR + len])
            return fail(o, OOFS_ECORRUPT, "damaged: %s: a pad in its attribute stream isn't 0", u);
        memcpy(prev, s + pos, 4);
        has_icon |= !memcmp(prev, "ICON", 4);
        items++;
    }
    if ((m->flags & OOFS_FL_CUSTOM_ICON) && !has_icon)
        return fail(o, OOFS_ECORRUPT, "damaged: %s: CUSTOM_ICON with no ICON item", u);
    if (items != count)
        return fail(o, OOFS_ECORRUPT, "damaged: %s: its attribute stream counts %u items, not the %lu it holds", u,
                    count, (unsigned long)items);
    return OOFS_OK;
}

/* The metadata's items and fields given to the entry made, the flags last: CUSTOM_ICON after its ICON, ARCHIVED
 * after every change that would clear it. */
static int apply(struct osg *o, uint32_t id, const uint8_t *b, const struct oofs_osg_meta *m)
{
    struct oofs_entry e;
    const uint8_t *s = b + OOFS_OSG_FIXED + m->name_length + (m->name_length & 1);
    uint32_t pos, len;
    int err;

    for (pos = OOFS_ATTR_HDR; m->attr_length && pos < m->attr_length; pos += OOFS_ATTR_HDR + len + (len & 1)) {
        len = oofs_get32le(s + pos + 4);
        err = oofs_attr_set(o->v, id, s + pos, s + pos + OOFS_ATTR_HDR, len);
        if (err)
            return err;
    }
    memset(&e, 0, sizeof e);
    e.flags = m->flags;
    memcpy(e.type, m->type, 4);
    memcpy(e.creator, m->creator, 4);
    memcpy(e.finder, m->finder, 32);
    e.created = m->created;
    e.modified = m->modified;
    return oofs_set(o->v, id, OOFS_SET_FLAGS | OOFS_SET_CREATED | OOFS_SET_MODIFIED | OOFS_SET_TYPE
                                  | OOFS_SET_CREATOR | OOFS_SET_FINDER, &e);
}

/* The entry from start to end of the file, made in folder parent (as name, if given) unless o->dry. */
static int unpack_entry(struct osg *o, uint64_t start, uint64_t end, uint32_t parent, const uint8_t *as,
                        uint16_t as_len, int d, uint32_t *id_out)
{
    struct oofs_osg_footer f;
    struct oofs_osg_meta m;
    struct oofs_entry e;
    struct oofs_file fl;
    uint8_t name[OOFS_NAME_MAX], *meta = 0;

    uint16_t nlen = 0;
    uint64_t data, pos, mstart;
    uint32_t crc = 0, done, c;
    int err;

    memset(&e, 0, sizeof e);
    if (d > TOOL_DEPTH)
        return fail(o, OOFS_ECORRUPT, "damaged: folders nested deeper than %d", TOOL_DEPTH);
    err = footer(o, start, end, &f, &data);
    if (err)
        return err;
    if (data != start)
        return fail(o, OOFS_ECORRUPT, "damaged: the footer at byte %llu gives lengths that don't add up",
                    (unsigned long long)(end - OOFS_OSG_FOOTER));
    /* an entry of a folder's file where the file should end: the file was cut short at that entry's end */
    if ((f.flags & OOFS_OSG_INNER) != (d ? OOFS_OSG_INNER : 0))
        return fail(o, OOFS_ECORRUPT, d ? "damaged: a whole OO-Single file inside a folder's, at byte %llu"
                                        : "cut short: it ends with an entry of a folder's OO-Single file (byte %llu)",
                    (unsigned long long)start);
    mstart = data + f.data_length;
    meta = malloc(f.meta_length);
    if (!meta)
        return fail(o, OOFS_EIO, "no memory for %lu bytes of metadata", (unsigned long)f.meta_length);
    err = get(o, mstart, meta, f.meta_length);
    if (!err && oofs_crc32c(0, meta, f.meta_length) != f.meta_crc)
        err = fail(o, OOFS_ECORRUPT, "damaged: the metadata at byte %llu fails its CRC", (unsigned long long)mstart);
    if (!err && oofs_osg_meta_decode(meta, f.meta_length, &m))
        err = fail(o, OOFS_ECORRUPT, "damaged: the metadata at byte %llu breaks the format's rules",
                   (unsigned long long)mstart);
    if (!err)
        err = meta_rest(o, meta, &m, name, &nlen);
    if (!err && as) {
        memcpy(name, as, as_len);
        nlen = as_len;
    }
    if (!err && o->dry)
        err = crc_of(o, data, f.data_length, &crc);
    if (!err && o->dry && crc != f.data_crc)
        err = fail(o, OOFS_ECORRUPT, "damaged: the data from byte %llu fails its CRC", (unsigned long long)data);
    if (err)
        goto out;

    if (!o->dry) {
        err = tool_create(o->v, parent, name, nlen, m.kind, 0, &e);
        if (err) {
            char u[OOFS_NAME_MAX * 2 + 1];
            tool_name_out(name, nlen, u);
            err = fail(o, err, "%s: can't be made: %s", u, oofs_strerror(err));
            goto out;
        }
        if (d == 0) {
            o->made = e.id;
            o->made_parent = parent;
            o->made_len = nlen;
            memcpy(o->made_name, name, nlen);
        }
        *id_out = e.id;
    }
    if (m.kind == OOFS_KIND_FILE && !o->dry) {
        err = oofs_open(o->v, e.id, &fl);
        for (pos = 0; !err && pos < f.data_length; pos += c) {
            c = f.data_length - pos < TOOL_CHUNK ? (uint32_t)(f.data_length - pos) : TOOL_CHUNK;
            err = get(o, data + pos, o->buf, c);
            if (!err) {
                crc = oofs_crc32c(crc, o->buf, c);
                err = oofs_write(o->v, &fl, (uint32_t)pos, o->buf, c, &done);
            }
        }
        if (!err && crc != f.data_crc)
            err = fail(o, OOFS_ECORRUPT, "the OO-Single file changed while it was unpacked");
        if (err) {
            err = fail(o, err, "the data can't be written: %s", oofs_strerror(err));
            goto out;
        }
    } else if (m.kind == OOFS_KIND_FOLDER) {
        /* the entries, from the last back: each ends where the one after it starts */
        uint32_t child = 0;
        uint64_t mdata;
        struct oofs_osg_footer cf;
        for (pos = data + f.data_length; pos > data; pos = mdata) {
            err = footer(o, data, pos, &cf, &mdata);
            if (err)
                goto out;
            err = unpack_entry(o, mdata, pos, o->dry ? 0 : e.id, 0, 0, d + 1, &child);
            if (err)
                goto out;
        }
    }
    if (!o->dry) {
        err = apply(o, e.id, meta, &m);
        if (err) {
            char u[OOFS_NAME_MAX * 2 + 1];
            tool_name_out(name, nlen, u);
            err = fail(o, err, "%s: its metadata can't be set: %s", u, oofs_strerror(err));
        }
    }
out:
    free(meta);
    return err;
}

static int start(struct osg *o, const struct osg_in *in, char *why, size_t whylen)
{
    memset(o, 0, sizeof *o);
    o->in = in;
    o->why = why;
    o->whylen = whylen;
    if (why)
        why[0] = 0;
    o->buf = malloc(TOOL_CHUNK);
    return o->buf ? OOFS_OK : fail(o, OOFS_EIO, "no memory");
}

int osg_verify(const struct osg_in *in, char *why, size_t whylen)
{
    struct osg o;
    uint32_t id;
    int err = start(&o, in, why, whylen);

    if (err)
        return err;
    o.dry = 1;
    err = unpack_entry(&o, 0, in->size, 0, 0, 0, 0, &id);
    free(o.buf);
    return err;
}

int osg_unpack(struct oofs *v, const struct osg_in *in, uint32_t parent, const uint8_t *name, uint16_t len,
               uint32_t *id, char *why, size_t whylen)
{
    struct osg o;
    int err = osg_verify(in, why, whylen);

    if (err)
        return err;
    err = start(&o, in, why, whylen);
    if (err)
        return err;
    o.v = v;
    err = unpack_entry(&o, 0, in->size, parent, name, len, 0, id);
    if (err && o.made)
        tool_rmtree(v, o.made_parent, o.made_name, o.made_len);    /* nothing half made is left */
    free(o.buf);
    return err;
}

int osg_name(const struct osg_in *in, char *out, char *why, size_t whylen)
{
    struct oofs_osg_footer f;
    struct oofs_osg_meta m;
    struct osg o;
    uint64_t data;
    uint8_t fixed[OOFS_OSG_FIXED];
    int err = start(&o, in, why, whylen);

    if (err)
        return err;
    err = footer(&o, 0, in->size, &f, &data);
    if (!err && (data != 0 || (f.flags & OOFS_OSG_INNER)))
        err = fail(&o, OOFS_ECORRUPT, "damaged, or cut short");
    if (!err)
        err = get(&o, data + f.data_length, fixed, OOFS_OSG_FIXED);
    if (!err && oofs_osg_meta_decode(fixed, f.meta_length, &m))
        err = fail(&o, OOFS_ECORRUPT, "damaged: the metadata");
    if (!err)
        err = get(&o, data + f.data_length + OOFS_OSG_FIXED, out, m.name_length);
    if (!err)
        out[m.name_length] = 0;
    free(o.buf);
    return err;
}
