/* single.c: F7's unit tests. OO-Single's footer and metadata (good, and each kind of bad), the attribute stream's
 * checks on bytes in memory, the manifest's parser (fs.md's example, and each kind of bad line), pack and unpack
 * (a file with every kind of metadata, and a bundle, packed and unpacked onto a fresh volume: the data the same
 * byte for byte, the metadata equal, the front of the file its data, fsck clean), damaged and hostile OO-Single
 * files (every truncation, every byte changed, names and nesting crafted with good CRCs: refused, nothing
 * written, the volume clean), and the bundle check (a good bundle, then each kind of problem). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oofs.h"
#include "oofs_host.h"
#include "tool.h"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); checks++; if (a_ != b_) { \
    failures++; fprintf(stderr, "%s:%d: %s is %lld, not %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)
#define DIE() do { fprintf(stderr, "%s:%d: a test's setup failed\n", __FILE__, __LINE__); exit(3); } while (0)
#define T(s) ((const uint8_t *)(s))

static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 18, 0, 0 } };

/* ---- volumes in RAM ---- */

struct vol {
    struct oofs_ramdev r;
    struct oofs v;
    uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
};

static void vol_make(struct vol *x, uint32_t sectors)
{
    struct oofs_mkfs_opts o;

    if (oofs_ramdev_init(&x->r, sectors))
        DIE();
    oofs_init(&x->v, &x->r.dev, oofs_hostclock, &clk, x->nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = sectors >> 1;
    o.block_shift = 10;
    o.node_shift = 12;
    o.log_nodes = oofs_mkfs_default_log(o.total_blocks, 10, 12);
    o.name = T("Single");
    o.name_length = 6;
    if (oofs_mkfs(&x->v, &o) || oofs_mount(&x->v, 0))
        DIE();
}

/* Unmounted, checked clean, mounted again. */
static int vol_clean(struct vol *x)
{
    struct oofs_check_result r;
    int ok;

    if (oofs_unmount(&x->v))
        return 0;
    ok = oofs_check(&x->v, 0, 0, 0, &r) == OOFS_OK && r.errors == 0;
    if (oofs_mount(&x->v, 0))
        DIE();
    return ok;
}

static void vol_free(struct vol *x)
{
    oofs_unmount(&x->v);
    oofs_ramdev_free(&x->r);
}

static uint32_t mk(struct vol *x, uint32_t parent, const char *name, uint16_t kind)
{
    struct oofs_entry e;

    if (tool_create(&x->v, parent, T(name), (uint16_t)strlen(name), kind, 1, &e))
        DIE();
    return e.id;
}

static uint32_t child(struct vol *x, uint32_t parent, const char *name)
{
    struct oofs_entry e;

    return oofs_lookup(&x->v, parent, T(name), (uint16_t)strlen(name), &e) ? 0 : e.id;
}

static void put(struct vol *x, uint32_t id, const void *b, uint32_t n)
{
    struct oofs_file f;
    uint32_t done;

    if (oofs_open(&x->v, id, &f) || oofs_truncate(&x->v, &f, 0)
        || (n && (oofs_write(&x->v, &f, 0, b, n, &done) || done != n)))
        DIE();
}

/* ---- OO-Single in memory ---- */

struct mem {
    uint8_t *p;
    size_t len, cap;
};

static int mem_put(void *user, const void *b, uint32_t n)
{
    struct mem *m = user;

    if (m->len + n > m->cap) {
        m->cap = (m->len + n) * 2 + 64;
        m->p = realloc(m->p, m->cap);
        if (!m->p)
            DIE();
    }
    memcpy(m->p + m->len, b, n);
    m->len += n;
    return 0;
}

static int mem_get(void *user, uint64_t off, void *b, uint32_t n)
{
    struct mem *m = user;

    if (off > m->len || n > m->len - off)
        return OOFS_EIO;
    memcpy(b, m->p + off, n);
    return 0;
}

static int pack(struct vol *x, uint32_t id, struct mem *m)
{
    struct oofs_entry e;
    struct osg_out out;
    char why[600];
    int err;

    m->len = 0;
    out.put = mem_put;
    out.user = m;
    if (oofs_get(&x->v, id, &e))
        DIE();
    err = osg_pack(&x->v, &e, &out, why, sizeof why);
    if (err)
        fprintf(stderr, "pack: %s\n", why);
    return err;
}

static char last_why[600];

static int unpack_n(struct vol *x, const uint8_t *p, size_t n, uint32_t parent, const char *as, uint32_t *id)
{
    struct mem m;
    struct osg_in in;

    m.p = (uint8_t *)p;
    m.len = m.cap = n;
    in.get = mem_get;
    in.user = &m;
    in.size = n;
    return osg_unpack(&x->v, &in, parent, (const uint8_t *)as, as ? (uint16_t)strlen(as) : 0, id, last_why,
                      sizeof last_why);
}

static int unpack(struct vol *x, struct mem *m, uint32_t parent, const char *as, uint32_t *id)
{
    return unpack_n(x, m->p, m->len, parent, as, id);
}

/* ---- the footer and the metadata ---- */

static void test_footer(void)
{
    struct oofs_osg_footer f = { 0, 0, 1234, 100, 0xDEADBEEFUL, 0x01020304UL }, g;
    uint8_t b[OOFS_OSG_FOOTER], c[OOFS_OSG_FOOTER];
    int i;

    oofs_osg_footer_encode(&f, b);
    CHECK(!memcmp(b, "OOSG", 4));
    CHECK_EQ(oofs_osg_footer_decode(b, &g), OOFS_OK);
    CHECK(g.data_length == 1234 && g.meta_length == 100 && g.data_crc == 0xDEADBEEFUL && g.meta_crc == 0x01020304UL);
    CHECK_EQ(oofs_get32le(b + 28), oofs_crc32c(0, b, 28));

    memcpy(c, b, 32);
    c[0] = 'X';
    CHECK_EQ(oofs_osg_footer_decode(c, &g), OOFS_ENOTOOFS);
    f.version = 1;                              /* a later version: refused by its number */
    oofs_osg_footer_encode(&f, c);
    CHECK_EQ(oofs_osg_footer_decode(c, &g), OOFS_EVERSION);
    CHECK_EQ(g.version, 1);
    f.version = 0;
    for (i = 6; i < 32; i++) {                  /* any byte past the version changed: the CRC */
        memcpy(c, b, 32);
        c[i] ^= 0x40;
        CHECK_EQ(oofs_osg_footer_decode(c, &g), OOFS_ECORRUPT);
    }
    f.flags = OOFS_OSG_INNER;
    oofs_osg_footer_encode(&f, c);
    CHECK(oofs_osg_footer_decode(c, &g) == OOFS_OK && g.flags == OOFS_OSG_INNER);
    f.flags = 0;
    memcpy(c, b, 32);                           /* a flag no version gives, and reserved bytes, the CRC made good */
    c[6] = 2;
    oofs_put32le(c + 28, oofs_crc32c(0, c, 28));
    CHECK_EQ(oofs_osg_footer_decode(c, &g), OOFS_ECORRUPT);
    memcpy(c, b, 32);
    c[25] = 1;
    oofs_put32le(c + 28, oofs_crc32c(0, c, 28));
    CHECK_EQ(oofs_osg_footer_decode(c, &g), OOFS_ECORRUPT);
    f.meta_length = 59;                         /* shorter than the metadata's fixed bytes */
    oofs_osg_footer_encode(&f, c);
    CHECK_EQ(oofs_osg_footer_decode(c, &g), OOFS_ECORRUPT);
}

static struct oofs_osg_meta meta_base;

static int meta_bad(void)
{
    struct oofs_osg_meta g;
    uint8_t c[OOFS_OSG_FIXED];

    oofs_osg_meta_encode(&meta_base, c);
    return oofs_osg_meta_decode(c, oofs_osg_meta_size(meta_base.name_length, meta_base.attr_length), &g)
           == OOFS_ECORRUPT;
}

static void test_meta(void)
{
    struct oofs_osg_meta m, g;
    uint8_t b[OOFS_OSG_FIXED], c[OOFS_OSG_FIXED];
    uint32_t size;

    memset(&m, 0, sizeof m);
    m.kind = OOFS_KIND_FILE;
    m.flags = OOFS_FL_LOCKED | OOFS_FL_ARCHIVED;
    memcpy(m.type, "TEXT", 4);
    memcpy(m.creator, "OODS", 4);
    oofs_date_pack(&clk.tm, &m.created);
    m.modified = m.created;
    m.finder[0] = 1;
    m.finder[31] = 2;
    m.name_length = 9;
    m.attr_length = 20;
    size = oofs_osg_meta_size(9, 20);
    CHECK_EQ(size, 60 + 10 + 20);
    CHECK_EQ(oofs_osg_meta_size(8, 0), 68);
    CHECK_EQ(oofs_osg_meta_size(1, 0xFFFFFFF0UL), 0);
    oofs_osg_meta_encode(&m, b);
    CHECK_EQ(oofs_osg_meta_decode(b, size, &g), OOFS_OK);
    CHECK(!memcmp(g.type, "TEXT", 4) && !memcmp(g.creator, "OODS", 4) && g.flags == m.flags
          && g.created == m.created && g.finder[31] == 2 && g.name_length == 9 && g.attr_length == 20);
    CHECK_EQ(oofs_osg_meta_decode(b, size + 1, &g), OOFS_ECORRUPT);     /* the lengths don't add up */

    meta_base = m; meta_base.kind = 3; CHECK(meta_bad());
    meta_base = m; meta_base.flags = 0x0040; CHECK(meta_bad());                 /* a reserved flag */
    meta_base = m; meta_base.flags = OOFS_FL_BUNDLE; CHECK(meta_bad());         /* BUNDLE on a file */
    meta_base = m; meta_base.created = 0x00200000UL; CHECK(meta_bad());         /* month 1, day 0 */
    meta_base = m; meta_base.modified = 0xFFFFFFFFUL; CHECK(meta_bad());
    meta_base = m; meta_base.name_length = 0; CHECK(meta_bad());
    meta_base = m; meta_base.name_length = OOFS_OSG_NAME_MAX + 1; CHECK(meta_bad());
    meta_base = m; meta_base.attr_length = 8; CHECK(meta_bad());                /* a stream with no item */
    memcpy(c, b, sizeof c);
    c[54] = 1;                                  /* reserved */
    CHECK_EQ(oofs_osg_meta_decode(c, size, &g), OOFS_ECORRUPT);
    m.kind = OOFS_KIND_FOLDER;
    m.flags = OOFS_FL_BUNDLE;
    oofs_osg_meta_encode(&m, c);
    CHECK_EQ(oofs_osg_meta_decode(c, size, &g), OOFS_OK);
}

static void test_attr_checks(void)
{
    uint8_t s[64];
    uint16_t count;
    uint32_t len;

    memset(s, 0, sizeof s);
    memcpy(s, "OOAT", 4);
    oofs_put16le(s + 6, 2);
    memcpy(s + 8, "CMNT", 4);
    oofs_put32le(s + 12, 3);                    /* 3 bytes and a pad: 12 in all */
    memcpy(s + 20, "ICON", 4);
    oofs_put32le(s + 24, 4);                    /* ends at 32 */
    CHECK_EQ(oofs_attr_hdr_check(s, 32, &count), OOFS_OK);
    CHECK_EQ(count, 2);
    CHECK_EQ(oofs_attr_item_check(s + 8, 0, 8, 32, &len), OOFS_OK);
    CHECK_EQ(len, 3);
    CHECK_EQ(oofs_attr_item_check(s + 20, s + 8, 20, 32, &len), OOFS_OK);
    CHECK_EQ(oofs_attr_item_check(s + 8, s + 20, 8, 32, &len), OOFS_ECORRUPT);     /* out of order */
    CHECK_EQ(oofs_attr_item_check(s + 8, s + 8, 8, 32, &len), OOFS_ECORRUPT);      /* twice */
    CHECK_EQ(oofs_attr_item_check(s + 20, s + 8, 20, 31, &len), OOFS_ECORRUPT);    /* past the stream */
    CHECK_EQ(oofs_attr_item_check(s + 20, s + 8, 26, 32, &len), OOFS_ECORRUPT);    /* no room for a header */
    CHECK_EQ(oofs_attr_hdr_check(s, 15, &count), OOFS_ECORRUPT);
    s[4] = 1;
    CHECK_EQ(oofs_attr_hdr_check(s, 32, &count), OOFS_ECORRUPT);                   /* version 1 */
    s[4] = 0;
    s[0] = 'X';
    CHECK_EQ(oofs_attr_hdr_check(s, 32, &count), OOFS_ECORRUPT);
    s[8] = ' ';
    CHECK_EQ(oofs_attr_item_check(s + 8, 0, 8, 32, &len), OOFS_ECORRUPT);          /* a tag's leading space */
    s[8] = 'C';
    oofs_put32le(s + 12, OOFS_ATTR_MAX + 1);
    CHECK_EQ(oofs_attr_item_check(s + 8, 0, 8, 0x30000UL, &len), OOFS_ECORRUPT);   /* past the limit */
}

/* ---- the manifest ---- */

static const char example[] =
    "NAME      = OO-Amp\n"
    "CREATOR   = OAMP\n"
    "VERSION   = 1.2\n"
    "REQUIRES  = 65816, OODOS 2.0\n"
    "\n"
    "DOCTYPE   = SIDF  ext=SID  icon=2  role=viewer\n"
    "DOCTYPE   = MODF  ext=MOD  icon=3  role=viewer\r\n"
    "DOCTYPE   = PLST  ext=PLS  icon=4  role=editor   ; its own documents\n"
    "; a comment line\n"
    "   \t\n"
    "OPENWITH  = MP3F  WAVF                           ; opens these too, not as their owner\n"
    "PREVIEW   = SIDF  module=PREVIEW.816\n"
    "TRANSLATE = MODF -> WAVF  module=RENDER.816\n"
    "COMMAND   = OOAMP";                          /* no newline at the end */

static int word_is(const struct oofs_mf_entry *e, int i, const char *s)
{
    return i < e->words && e->wlen[i] == strlen(s) && !memcmp(e->value + e->woff[i], s, e->wlen[i]);
}

/* text has exactly one bad line, of kind bad, at line. */
static int one_bad(const char *text, int bad, uint32_t line)
{
    struct oofs_mf m;
    struct oofs_mf_entry e;
    int r, got = 0, ok = 0;

    oofs_mf_init(&m, T(text), (uint32_t)strlen(text));
    while ((r = oofs_mf_next(&m, &e)) != 0)
        if (r < 0) {
            got++;
            ok = e.bad == bad && e.line == line;
        }
    return got == 1 && ok;
}

static void test_manifest(void)
{
    struct oofs_mf m;
    struct oofs_mf_entry e;
    uint8_t code[4];
    const uint8_t *val;
    uint8_t vlen;
    char longline[300], many[200];
    int r, n = 0, i;

    oofs_mf_init(&m, T(example), (uint32_t)strlen(example));
    while ((r = oofs_mf_next(&m, &e)) == 1) {
        n++;
        if (n == 1)
            CHECK(e.key_id == OOFS_MK_NAME && e.line == 1 && e.value_len == 6 && !memcmp(e.value, "OO-Amp", 6));
        if (n == 2)
            CHECK(e.key_id == OOFS_MK_CREATOR && word_is(&e, 0, "OAMP"));
        if (n == 4)
            CHECK(e.key_id == OOFS_MK_REQUIRES && e.words == 3 && e.value_len == 16);
        if (n == 5)
            CHECK(e.key_id == OOFS_MK_DOCTYPE && e.line == 6 && e.words == 4 && word_is(&e, 0, "SIDF")
                  && word_is(&e, 3, "role=viewer"));
        if (n == 6)
            CHECK(e.line == 7 && word_is(&e, 3, "role=viewer"));            /* CR LF */
        if (n == 7)
            CHECK(e.line == 8 && e.words == 4 && word_is(&e, 3, "role=editor"));   /* the comment left off */
        if (n == 8)
            CHECK(e.key_id == OOFS_MK_OPENWITH && e.line == 11 && e.words == 2 && word_is(&e, 1, "WAVF"));
        if (n == 9)
            CHECK(e.key_id == OOFS_MK_PREVIEW && word_is(&e, 1, "module=PREVIEW.816"));
        if (n == 10)
            CHECK(e.key_id == OOFS_MK_TRANSLATE && e.words == 4 && word_is(&e, 1, "->"));
        if (n == 11)
            CHECK(e.key_id == OOFS_MK_COMMAND && e.line == 14 && word_is(&e, 0, "OOAMP"));
    }
    CHECK_EQ(r, 0);
    CHECK_EQ(n, 11);

    /* each kind of bad line, by its line, the parser going on past it */
    memset(longline, 'x', sizeof longline);
    memcpy(longline, "NAME = ", 7);
    longline[256] = 0;                          /* 256 bytes */
    CHECK(one_bad(longline, OOFS_MB_LONG, 1));
    oofs_mf_init(&m, T(longline), 255);         /* 255: an entry */
    CHECK_EQ(oofs_mf_next(&m, &e), 1);
    CHECK(one_bad("NAME = a\nNAME = b\x01\nCOMMAND = c\n", OOFS_MB_CHAR, 2));
    CHECK(one_bad("NAME = a\x7F", OOFS_MB_CHAR, 1));
    CHECK(one_bad("\nname = x\n", OOFS_MB_KEY, 2));
    CHECK(one_bad("= x\n", OOFS_MB_KEY, 1));
    CHECK(one_bad("_NAME = x\n", OOFS_MB_KEY, 1));
    CHECK(one_bad("ABCDEFGHIJKLMNOP = x\n", OOFS_MB_KEY, 1));      /* 16 characters */
    CHECK(one_bad("NA-ME = x\n", OOFS_MB_KEY, 1));
    CHECK(one_bad("NAME x\n", OOFS_MB_EQUALS, 1));
    CHECK(one_bad("NAME\n", OOFS_MB_EQUALS, 1));
    CHECK(one_bad("NAME =   ; nothing\n", OOFS_MB_EMPTY, 1));
    strcpy(many, "OPENWITH =");
    for (i = 0; i < 17; i++)
        strcat(many, " TEXT");
    CHECK(one_bad(many, OOFS_MB_WORDS, 1));
    many[strlen(many) - 5] = 0;                 /* 16 words: an entry */
    oofs_mf_init(&m, T(many), (uint32_t)strlen(many));
    CHECK_EQ(oofs_mf_next(&m, &e), 1);
    CHECK_EQ(e.words, 16);
    oofs_mf_init(&m, T("A1_B = x\nFUTURE = y z\n"), 22);
    CHECK(oofs_mf_next(&m, &e) == 1 && e.key_id == OOFS_MK_OTHER && e.key_len == 4);
    CHECK(oofs_mf_next(&m, &e) == 1 && e.key_id == OOFS_MK_OTHER && e.words == 2);
    CHECK_EQ(oofs_mf_next(&m, &e), 0);
    oofs_mf_init(&m, T(""), 0);
    CHECK_EQ(oofs_mf_next(&m, &e), 0);

    CHECK(oofs_mf_code(T("ZIP"), 3, code) == 0 && !memcmp(code, "ZIP ", 4));
    CHECK(oofs_mf_code(T("PNGf"), 4, code) == 0 && !memcmp(code, "PNGf", 4));
    CHECK_EQ(oofs_mf_code(T("TOOLONG"), 7, code), OOFS_EINVAL);
    CHECK_EQ(oofs_mf_code(T(""), 0, code), OOFS_EINVAL);
    CHECK_EQ(oofs_mf_code(T("A\x01"), 2, code), OOFS_EINVAL);
    CHECK(oofs_mf_pair(T("ext=SID"), 7, "ext", &val, &vlen) == 1 && vlen == 3 && !memcmp(val, "SID", 3));
    CHECK(oofs_mf_pair(T("icon="), 5, "icon", &val, &vlen) == 1 && vlen == 0);
    CHECK_EQ(oofs_mf_pair(T("extra=1"), 7, "ext", &val, &vlen), 0);
    CHECK_EQ(oofs_mf_pair(T("ext"), 3, "ext", &val, &vlen), 0);
}

/* ---- pack and unpack ---- */

static uint8_t data[200000], back[200000], big_item[OOFS_ATTR_MAX];
static uint8_t va[OOFS_ATTR_MAX], vb[OOFS_ATTR_MAX];

static void fill(uint8_t *b, uint32_t n, uint32_t seed)
{
    uint32_t i, x = seed * 2654435761u + 1;

    for (i = 0; i < n; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b[i] = (uint8_t)x;
    }
}

/* Two entries' metadata the same: every field a copy keeps (not the ID, the parent, the access date, the
 * counters), and every item. */
static int same_meta(struct vol *a, uint32_t ia, struct vol *b, uint32_t ib)
{
    struct oofs_entry x, y;
    uint8_t ta[4], tb[4], pa[4], pb[4];
    uint32_t la, lb;
    int ea, eb, first = 1;

    if (oofs_get(&a->v, ia, &x) || oofs_get(&b->v, ib, &y))
        return 0;
    if (x.kind != y.kind || x.flags != y.flags || memcmp(x.type, y.type, 4) || memcmp(x.creator, y.creator, 4)
        || x.created != y.created || x.modified != y.modified || memcmp(x.finder, y.finder, 32)
        || (x.kind == OOFS_KIND_FILE && x.data_length != y.data_length) || x.attr_length != y.attr_length)
        return 0;
    for (;;) {
        ea = oofs_attr_next(&a->v, ia, first ? 0 : pa, ta, &la);
        eb = oofs_attr_next(&b->v, ib, first ? 0 : pb, tb, &lb);
        first = 0;
        if (ea != eb)
            return 0;
        if (ea)
            return ea == OOFS_ENOENT;
        if (memcmp(ta, tb, 4) || la != lb || oofs_attr_get(&a->v, ia, ta, va, sizeof va, &la)
            || oofs_attr_get(&b->v, ib, tb, vb, sizeof vb, &lb) || memcmp(va, vb, la))
            return 0;
        memcpy(pa, ta, 4);
        memcpy(pb, tb, 4);
    }
}

static int same_data(struct vol *a, uint32_t ia, struct vol *b, uint32_t ib)
{
    struct oofs_file fa, fb;
    uint32_t ga = 0, gb = 0;

    if (oofs_open(&a->v, ia, &fa) || oofs_open(&b->v, ib, &fb) || fa.length != fb.length
        || fa.length > sizeof data)
        return 0;
    if (fa.length && (oofs_read(&a->v, &fa, 0, data, fa.length, &ga) || oofs_read(&b->v, &fb, 0, back, fb.length, &gb)))
        return 0;
    return ga == gb && !memcmp(data, back, ga);
}

/* Two trees the same: names, kinds, data and metadata, entry by entry (recursion: a test's helper). */
static int same_tree(struct vol *a, uint32_t ia, struct vol *b, uint32_t ib)
{
    struct oofs_entry x, y;
    int ex, ey;

    if (!ia || !ib || !same_meta(a, ia, b, ib) || oofs_get(&a->v, ia, &x))
        return 0;
    if (x.kind == OOFS_KIND_FILE)
        return same_data(a, ia, b, ib);
    ex = oofs_readdir(&a->v, ia, 0, &x);
    ey = oofs_readdir(&b->v, ib, 0, &y);
    while (!ex && !ey) {
        if (x.name_length != y.name_length || memcmp(x.name, y.name, x.name_length)
            || !same_tree(a, x.id, b, y.id))
            return 0;
        ex = oofs_readdir(&a->v, ia, &x, &x);
        ey = oofs_readdir(&b->v, ib, &y, &y);
    }
    return ex == OOFS_ENOENT && ey == OOFS_ENOENT;
}

/* A file with every kind of metadata: data, type, creator, Finder info, both dates, every flag a file may have,
 * and items (a comment, an icon, the backup date, an application's, an empty one, one at the limit). */
static uint32_t rich_file(struct vol *x, uint32_t parent, const char *name, uint32_t n)
{
    struct oofs_entry e;
    struct oofs_tm tm = { 2001, 2, 3, 4, 5, 6 };
    uint8_t bk[4];
    uint32_t id = mk(x, parent, name, OOFS_KIND_FILE), d;

    fill(data, n, id);
    if (n)
        put(x, id, data, n);
    fill(big_item, OOFS_ATTR_MAX, 7);
    oofs_date_pack(&tm, &d);
    oofs_put32le(bk, d);
    if (oofs_attr_set(&x->v, id, T("CMNT"), "read me first", 13) || oofs_attr_set(&x->v, id, T("ICON"), "\0\377\0", 3)
        || oofs_attr_set(&x->v, id, T("BKUP"), bk, 4) || oofs_attr_set(&x->v, id, T("app1"), "", 0)
        || oofs_attr_set(&x->v, id, T("zz z"), big_item, OOFS_ATTR_MAX))
        DIE();
    if (oofs_get(&x->v, id, &e))
        DIE();
    memcpy(e.type, "TEXT", 4);
    memcpy(e.creator, "mydb", 4);
    memset(e.finder, 0xA5, 32);
    e.finder[0] = 0;
    e.created = d;
    tm.year = 2020;
    oofs_date_pack(&tm, &e.modified);
    e.flags = OOFS_FL_LOCKED | OOFS_FL_HIDDEN | OOFS_FL_SYSTEM | OOFS_FL_CUSTOM_ICON | OOFS_FL_ARCHIVED;
    if (oofs_set(&x->v, id, OOFS_SET_FLAGS | OOFS_SET_TYPE | OOFS_SET_CREATOR | OOFS_SET_FINDER | OOFS_SET_CREATED
                                | OOFS_SET_MODIFIED, &e))
        DIE();
    return id;
}

static const char info_good[] =
    "NAME      = Docs\n"
    "CREATOR   = OODS\n"
    "VERSION   = 1.0\n"
    "REQUIRES  = 65816, OODOS 2.0\n"
    "DOCTYPE   = TEXT  ext=TXT  icon=1  role=editor\n"
    "OPENWITH  = class:IMAG  PNGf  mydb\n"
    "PREVIEW   = TEXT  module=RES/PREVIEW.816\n"
    "TRANSLATE = TEXT -> BINA  module=RES/PREVIEW.816\n"
    "COMMAND   = DOCS\n";

/* An application bundle: its INFO, DOCS.816, ICONS and RES/PREVIEW.816; BUNDLE, APPL, OODS. */
static uint32_t make_bundle(struct vol *x, uint32_t parent, const char *name, const char *info)
{
    struct oofs_entry e;
    uint32_t id = mk(x, parent, name, OOFS_KIND_FOLDER), f, res;

    f = mk(x, id, "INFO", OOFS_KIND_FILE);
    put(x, f, info, (uint32_t)strlen(info));
    f = mk(x, id, "DOCS.816", OOFS_KIND_FILE);     /* X816 by its extension */
    put(x, f, "\xEA\x60", 2);
    f = mk(x, id, "ICONS", OOFS_KIND_FILE);
    put(x, f, "icons", 5);
    res = mk(x, id, "RES", OOFS_KIND_FOLDER);
    f = mk(x, res, "PREVIEW.816", OOFS_KIND_FILE);
    put(x, f, "\x60", 1);
    if (oofs_get(&x->v, id, &e))
        DIE();
    e.flags = OOFS_FL_BUNDLE;
    memcpy(e.type, "APPL", 4);
    memcpy(e.creator, "OODS", 4);
    if (oofs_set(&x->v, id, OOFS_SET_FLAGS | OOFS_SET_TYPE | OOFS_SET_CREATOR, &e)
        || oofs_attr_set(&x->v, id, T("CMNT"), "a bundle", 8))
        DIE();
    return id;
}

/* The bundle check: its problems; and whether one (or a note, with note) held want, on line (0: any). */
static int bc_count, bc_notes, bc_found;
static const char *bc_want;
static uint32_t bc_line;
static int bc_note, bc_show;

static void bc_report(void *user, int level, uint32_t line, const char *msg)
{
    (void)user;
    if (bc_show)
        fprintf(stderr, "  %s line %lu: %s\n", level ? "problem" : "note", (unsigned long)line, msg);
    if (level == BC_PROBLEM)
        bc_count++;
    else
        bc_notes++;
    if (bc_want && strstr(msg, bc_want) && (level == BC_NOTE) == bc_note && (!bc_line || line == bc_line))
        bc_found = 1;
}

static int problems(struct vol *x, uint32_t id, const char *want, uint32_t line)
{
    struct oofs_entry e;
    int r;

    bc_count = bc_notes = bc_found = 0;
    bc_want = want;
    bc_line = line;
    if (oofs_get(&x->v, id, &e))
        DIE();
    r = bundle_check(&x->v, &e, bc_report, 0);
    if (r != bc_count)
        return -1;
    return r;
}

static void test_round_trip(void)
{
    static struct vol a, b;
    struct mem m = { 0, 0, 0 };
    struct oofs_osg_footer f;
    struct osg_in in;
    struct oofs_entry e;
    uint32_t file, empty, app, top, id, id2;
    char name[OOFS_OSG_NAME_MAX + 1];

    vol_make(&a, 16384);
    vol_make(&b, 16384);
    file = rich_file(&a, OOFS_ID_ROOT, "R\xe9sum\xe9.txt", 150000);
    CHECK_EQ(pack(&a, file, &m), OOFS_OK);
    /* the data first: the front of the file is the file's data, byte for byte; the footer at the very end */
    fill(data, 150000, file);
    CHECK(m.len > 150000 + 32 && !memcmp(m.p, data, 150000));
    CHECK_EQ(oofs_osg_footer_decode(m.p + m.len - 32, &f), OOFS_OK);
    CHECK_EQ(f.data_length, 150000);
    CHECK_EQ(f.data_length + f.meta_length + 32, m.len);
    /* the name as UTF-8 */
    in.get = mem_get;
    in.user = &m;
    in.size = m.len;
    CHECK(osg_name(&in, name, last_why, sizeof last_why) == 0 && !strcmp(name, "R\xc3\xa9sum\xc3\xa9.txt"));

    CHECK_EQ(unpack(&b, &m, OOFS_ID_ROOT, 0, &id), OOFS_OK);
    CHECK(same_meta(&a, file, &b, id));
    CHECK(same_data(&a, file, &b, id));
    CHECK(vol_clean(&a) && vol_clean(&b));
    CHECK_EQ(unpack(&b, &m, OOFS_ID_ROOT, 0, &id2), OOFS_EEXIST);   /* there already: refused, nothing changed */
    CHECK(strstr(last_why, "can't be made") != 0);
    CHECK_EQ(unpack(&b, &m, OOFS_ID_ROOT, "copy.txt", &id2), OOFS_OK);       /* under another name */
    CHECK(same_meta(&a, file, &b, id2) && same_data(&a, file, &b, id2));

    empty = mk(&a, OOFS_ID_ROOT, "empty", OOFS_KIND_FILE);          /* no data, no items */
    CHECK_EQ(pack(&a, empty, &m), OOFS_OK);
    CHECK_EQ(m.len, 32 + 60 + 6);
    CHECK_EQ(unpack(&b, &m, OOFS_ID_ROOT, 0, &id), OOFS_OK);
    CHECK(same_meta(&a, empty, &b, id) && same_data(&a, empty, &b, id));

    /* a bundle, and a folder holding it with a file beside: the bundle flag back, every entry the same */
    top = mk(&a, OOFS_ID_ROOT, "Apps", OOFS_KIND_FOLDER);
    app = make_bundle(&a, top, "Docs.app", info_good);
    rich_file(&a, top, "notes", 1000);
    mk(&a, top, "nothing", OOFS_KIND_FOLDER);
    CHECK_EQ(problems(&a, app, 0, 0), 0);
    CHECK_EQ(pack(&a, top, &m), OOFS_OK);
    CHECK_EQ(unpack(&b, &m, OOFS_ID_ROOT, 0, &id), OOFS_OK);
    CHECK(same_tree(&a, top, &b, id));
    CHECK(vol_clean(&a) && vol_clean(&b));
    CHECK(oofs_lookup(&b.v, id, T("Docs.app"), 8, &e) == 0 && (e.flags & OOFS_FL_BUNDLE));
    CHECK_EQ(problems(&b, e.id, 0, 0), 0);
    /* the bundle alone, unpacked beside: IDs don't matter, only names */
    CHECK_EQ(pack(&a, app, &m), OOFS_OK);
    CHECK_EQ(unpack(&b, &m, OOFS_ID_ROOT, 0, &id2), OOFS_OK);
    CHECK(same_tree(&a, app, &b, id2));
    CHECK_EQ(problems(&b, id2, 0, 0), 0);
    /* the root packs as a folder named as the volume */
    CHECK_EQ(pack(&a, OOFS_ID_ROOT, &m), OOFS_OK);
    in.size = m.len;
    CHECK(osg_name(&in, name, last_why, sizeof last_why) == 0 && !strcmp(name, "Single"));
    CHECK_EQ(unpack(&b, &m, OOFS_ID_ROOT, 0, &id), OOFS_OK);
    CHECK(same_tree(&a, top, &b, child(&b, id, "Apps")));
    CHECK(vol_clean(&b));
    free(m.p);
    vol_free(&a);
    vol_free(&b);
}

/* ---- damaged and hostile OO-Single files ---- */

static int craft_inner;                 /* craft an entry of a folder's file */

/* An OO-Single entry appended to m, its CRCs good: name (n bytes as given), the data (a file's bytes, or a
 * folder's entries), an attribute stream (or none). */
static void craft(struct mem *m, const char *name, size_t n, uint16_t kind, uint16_t flags, const uint8_t *d,
                  uint32_t dlen, const uint8_t *attr, uint32_t alen, uint16_t version)
{
    struct oofs_osg_meta mt;
    struct oofs_osg_footer f;
    uint8_t meta[2048], foot[32];
    uint32_t mlen = oofs_osg_meta_size((uint16_t)n, alen);

    memset(&mt, 0, sizeof mt);
    mt.kind = kind;
    mt.flags = flags;
    mt.name_length = (uint16_t)n;
    mt.attr_length = alen;
    memset(meta, 0, sizeof meta);
    oofs_osg_meta_encode(&mt, meta);
    memcpy(meta + 60, name, n);
    if (alen)
        memcpy(meta + 60 + n + (n & 1), attr, alen);
    memset(&f, 0, sizeof f);
    f.version = version;
    f.flags = craft_inner ? OOFS_OSG_INNER : 0;
    f.data_length = dlen;
    f.meta_length = mlen;
    f.data_crc = oofs_crc32c(0, d, dlen);
    f.meta_crc = oofs_crc32c(0, meta, mlen);
    oofs_osg_footer_encode(&f, foot);
    mem_put(m, d, dlen);
    mem_put(m, meta, mlen);
    mem_put(m, foot, 32);
}

/* The volume as a hostile file must leave it: the root's entries and the counts as they were. */
static uint32_t census(struct vol *x)
{
    struct oofs_entry e;
    uint32_t n = 0;
    int err;

    for (err = oofs_readdir(&x->v, OOFS_ID_ROOT, 0, &e); !err; err = oofs_readdir(&x->v, OOFS_ID_ROOT, &e, &e))
        n = n * 31 + e.id;
    return n ^ (x->v.hdr.file_count << 8) ^ (x->v.hdr.folder_count << 20) ^ x->v.hdr.free_blocks;
}

static int refused(struct vol *x, const struct mem *m, uint32_t target, const char *want)
{
    uint32_t before = census(x), id;
    int err = unpack_n(x, m->p, m->len, target, 0, &id);

    if (err == OOFS_OK || census(x) != before)
        return 0;
    if (want && !strstr(last_why, want)) {
        fprintf(stderr, "  wanted \"%s\", got \"%s\"\n", want, last_why);
        return 0;
    }
    return 1;
}

static void test_hostile(void)
{
    static struct vol a, x;
    struct mem m = { 0, 0, 0 }, inner = { 0, 0, 0 }, t = { 0, 0, 0 };
    uint8_t attr[32];
    uint32_t top, target, before, id, i;
    size_t k;
    int all_refused = 1, all_same = 1, err;

    vol_make(&a, 8192);
    vol_make(&x, 8192);
    top = mk(&a, OOFS_ID_ROOT, "H", OOFS_KIND_FOLDER);
    id = mk(&a, top, "f.txt", OOFS_KIND_FILE);
    put(&a, id, "hostile files are refused, and change nothing", 46);
    if (oofs_attr_set(&a.v, id, T("CMNT"), "c", 1))
        DIE();
    mk(&a, top, "sub", OOFS_KIND_FOLDER);
    CHECK_EQ(pack(&a, top, &m), OOFS_OK);
    target = mk(&x, OOFS_ID_ROOT, "target", OOFS_KIND_FOLDER);
    mk(&x, OOFS_ID_ROOT, "keep.txt", OOFS_KIND_FILE);

    /* every truncation, from the end and from the front */
    before = census(&x);
    for (k = 0; k < m.len; k++) {
        err = unpack_n(&x, m.p, k, target, 0, &id);
        all_refused &= err != OOFS_OK;
        err = unpack_n(&x, m.p + m.len - k, k, target, 0, &id);
        all_refused &= err != OOFS_OK;
        all_same &= census(&x) == before;
    }
    CHECK(all_refused);
    CHECK(all_same);
    /* every byte changed: a CRC (or the footer's rules) finds each */
    for (k = 0; k < m.len; k++) {
        m.p[k] ^= 0x20;
        err = unpack_n(&x, m.p, m.len, target, 0, &id);
        all_refused &= err != OOFS_OK;
        m.p[k] ^= 0x20;
    }
    CHECK(all_refused);
    CHECK(census(&x) == before);
    CHECK(vol_clean(&x));
    CHECK_EQ(unpack(&x, &m, target, 0, &id), OOFS_OK);        /* whole, it unpacks */

    /* crafted, every CRC good: names that would leave the target, or that no volume holds */
    {
        static const char *const bad[] = { "..", ".", "a/b", "../../etc", "/", "x\0y", "\xff", "\xe2\x82\xac",
                                           "a:b", "\xc2\xa0" };
        static const size_t blen[] = { 2, 1, 3, 9, 1, 3, 1, 3, 3, 2 };
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            t.len = 0;
            craft(&t, bad[i], blen[i], OOFS_KIND_FILE, 0, T("x"), 1, 0, 0, 0);
            CHECK(refused(&x, &t, target, "a name no volume can hold"));
            inner.len = 0;                      /* and inside a folder */
            craft_inner = 1;
            craft(&inner, bad[i], blen[i], OOFS_KIND_FILE, 0, T("x"), 1, 0, 0, 0);
            craft_inner = 0;
            t.len = 0;
            craft(&t, "ok", 2, OOFS_KIND_FOLDER, 0, inner.p, (uint32_t)inner.len, 0, 0, 0);
            CHECK(refused(&x, &t, target, "a name no volume can hold"));
        }
    }
    /* a name twice in a folder: made, then found, then everything made removed */
    inner.len = 0;
    craft_inner = 1;
    craft(&inner, "same", 4, OOFS_KIND_FILE, 0, T("1"), 1, 0, 0, 0);
    craft(&inner, "SAME", 4, OOFS_KIND_FILE, 0, T("2"), 1, 0, 0, 0);
    craft_inner = 0;
    t.len = 0;
    craft(&t, "twice", 5, OOFS_KIND_FOLDER, 0, inner.p, (uint32_t)inner.len, 0, 0, 0);
    CHECK(refused(&x, &t, target, "can't be made"));
    CHECK_EQ(child(&x, target, "twice"), 0);
    /* folders nested past the limit */
    inner.len = 0;
    craft_inner = 1;
    craft(&inner, "leaf", 4, OOFS_KIND_FILE, 0, T("x"), 1, 0, 0, 0);
    for (i = 0; i < TOOL_DEPTH + 2; i++) {
        t.len = 0;
        craft_inner = i < TOOL_DEPTH + 1;
        craft(&t, "d", 1, OOFS_KIND_FOLDER, 0, inner.p, (uint32_t)inner.len, 0, 0, 0);
        inner.len = 0;
        mem_put(&inner, t.p, (uint32_t)t.len);
    }
    CHECK(refused(&x, &t, target, "nested deeper"));
    /* bytes in a folder's data that aren't an entry */
    inner.len = 0;
    mem_put(&inner, "junk", 4);
    craft_inner = 1;
    craft(&inner, "f", 1, OOFS_KIND_FILE, 0, T("x"), 1, 0, 0, 0);
    craft_inner = 0;
    t.len = 0;
    craft(&t, "junky", 5, OOFS_KIND_FOLDER, 0, inner.p, (uint32_t)inner.len, 0, 0, 0);
    CHECK(refused(&x, &t, target, "damaged"));
    /* a folder's entry where a file should end (cut short at that entry), and a whole file inside a folder's */
    t.len = 0;
    craft_inner = 1;
    craft(&t, "cut", 3, OOFS_KIND_FILE, 0, T("x"), 1, 0, 0, 0);
    craft_inner = 0;
    CHECK(refused(&x, &t, target, "cut short"));
    inner.len = 0;
    craft(&inner, "whole", 5, OOFS_KIND_FILE, 0, T("x"), 1, 0, 0, 0);
    t.len = 0;
    craft(&t, "outer", 5, OOFS_KIND_FOLDER, 0, inner.p, (uint32_t)inner.len, 0, 0, 0);
    CHECK(refused(&x, &t, target, "inside a folder's"));
    /* a later version */
    t.len = 0;
    craft(&t, "v1", 2, OOFS_KIND_FILE, 0, T("x"), 1, 0, 0, 1);
    CHECK(refused(&x, &t, target, "OO-Single version 1"));
    /* not an OO-Single file at all */
    t.len = 0;
    mem_put(&t, "just some text, nothing more, and long enough for a footer\n", 59);
    CHECK(refused(&x, &t, target, "not an OO-Single file"));
    /* CUSTOM_ICON with no ICON; BUNDLE on a file; an attribute stream whose count is wrong */
    memset(attr, 0, sizeof attr);
    memcpy(attr, "OOAT", 4);
    oofs_put16le(attr + 6, 2);
    memcpy(attr + 8, "CMNT", 4);
    oofs_put32le(attr + 12, 2);
    t.len = 0;
    craft(&t, "i", 1, OOFS_KIND_FILE, OOFS_FL_CUSTOM_ICON, T("x"), 1, attr, 18, 0);
    CHECK(refused(&x, &t, target, "CUSTOM_ICON"));
    t.len = 0;
    craft(&t, "c", 1, OOFS_KIND_FILE, 0, T("x"), 1, attr, 18, 0);
    CHECK(refused(&x, &t, target, "counts 2 items"));
    t.len = 0;
    craft(&t, "b", 1, OOFS_KIND_FILE, OOFS_FL_BUNDLE, T("x"), 1, 0, 0, 0);
    CHECK(refused(&x, &t, target, "breaks the format's rules"));
    oofs_put16le(attr + 6, 1);                  /* and good: it unpacks */
    t.len = 0;
    craft(&t, "good", 4, OOFS_KIND_FILE, 0, T("x"), 1, attr, 18, 0);
    CHECK_EQ(unpack(&x, &t, target, 0, &id), OOFS_OK);
    /* a full volume, after the check: what was made is removed */
    {
        static uint8_t lots[600000];
        uint32_t fid;
        fill(lots, sizeof lots, 3);
        fid = mk(&a, OOFS_ID_ROOT, "lots", OOFS_KIND_FILE);
        put(&a, fid, lots, sizeof lots);
        inner.len = 0;
        CHECK_EQ(pack(&a, fid, &inner), OOFS_OK);
        t.len = 0;
        for (i = 0; i < 8; i++) {           /* 8 x 600 KB: more than the 4 MiB volume holds */
            char nm[8];
            sprintf(nm, "l%u", (unsigned)i);
            /* the same bytes under eight names: craft each */
            craft_inner = 1;
            craft(&t, nm, 2, OOFS_KIND_FILE, 0, lots, sizeof lots, 0, 0, 0);
            craft_inner = 0;
        }
        inner.len = 0;
        craft(&inner, "full", 4, OOFS_KIND_FOLDER, 0, t.p, (uint32_t)t.len, 0, 0, 0);
        CHECK(refused(&x, &inner, target, "no space"));
        CHECK_EQ(child(&x, target, "full"), 0);
    }
    CHECK(vol_clean(&x));
    free(m.p);
    free(inner.p);
    free(t.p);
    vol_free(&a);
    vol_free(&x);
}

/* ---- the bundle check ---- */

struct bcase {
    const char *info;               /* INFO's text, or 0 for info_good */
    int change;                     /* a change to the bundle made by the test */
    const char *want;               /* a problem (or note) that holds this */
    uint32_t line;                  /* on this line of INFO (0: any) */
    int note;                       /* want is a note, and there are no problems */
};

#define I(s) "NAME = Docs\nCREATOR = OODS\nCOMMAND = DOCS\n" s

static const struct bcase cases[] = {
    { 0, 1, "BUNDLE flag isn't set", 0, 0 },
    { 0, 2, "no type", 0, 0 },
    { 0, 3, "type 'ZZZZ' not registered", 0, 0 },
    { 0, 4, "no creator", 0, 0 },
    { 0, 5, "no INFO", 0, 0 },
    { 0, 6, "INFO is a folder", 0, 0 },
    { 0, 7, "over 16 KiB", 0, 0 },
    { 0, 8, "no executable DOCS.816", 9, 0 },
    { 0, 9, "not X816", 9, 0 },
    { 0, 10, "DOCS.816 is empty", 9, 0 },
    { 0, 11, "DOCS.816 is a folder", 9, 0 },
    { 0, 12, "no ICONS file", 5, 0 },
    { 0, 13, "usually ends .app", 0, 1 },
    { 0, 14, "the folder's creator is 'OAMP'", 2, 0 },
    { 0, 15, "not a folder", 0, 0 },
    { 0, 16, "module=RES/PREVIEW.816 is type 'BINA'", 7, 0 },
    { "NAME = Docs\nCREATOR = OODS\nCOMMAND DOCS\n", 0, "no '=' after the key", 3, 0 },
    { "CREATOR = OODS\nCOMMAND = DOCS\n", 0, "INFO has no NAME", 0, 0 },
    { "NAME = Docs\nCOMMAND = DOCS\n", 0, "INFO has no CREATOR", 0, 0 },
    { "NAME = Docs\nCREATOR = OODS\n", 0, "INFO has no COMMAND", 0, 0 },
    { I("NAME = Again\n"), 0, "NAME given twice (first on line 1)", 4, 0 },
    { "NAME = Docs\nCREATOR = TOOLONG\nCOMMAND = DOCS\n", 0, "CREATOR is one code", 2, 0 },
    { "NAME = Docs\nCREATOR = ZZZZ\nCOMMAND = DOCS\n", 0, "CREATOR 'ZZZZ' not registered", 2, 0 },
    { I("VERSION = 1..2\n"), 0, "VERSION is numbers", 4, 0 },
    { I("REQUIRES = 65816,, OODOS 2.0\n"), 0, "empty requirement", 4, 0 },
    { I("DOCTYPE = ZZZZ role=editor\n"), 0, "type 'ZZZZ' not registered", 4, 0 },
    { I("DOCTYPE = TEXT role=editor\nDOCTYPE = TEXT role=viewer\n"), 0, "DOCTYPE 'TEXT' given twice", 5, 0 },
    { I("DOCTYPE = TEXT ext=TOOLONGEXT role=viewer\n"), 0, "1-8 letters or digits", 4, 0 },
    { I("DOCTYPE = SIDF ext=TXT role=viewer\n"), 0, "the registry gives that extension to 'TEXT'", 4, 0 },
    { I("DOCTYPE = TEXT icon=999 role=viewer\n"), 0, "an icon is a number", 4, 0 },
    { I("DOCTYPE = TEXT\n"), 0, "needs one role", 4, 0 },
    { I("DOCTYPE = TEXT role=owner\n"), 0, "the role is editor or viewer", 4, 0 },
    { I("DOCTYPE = TEXT size=3 role=viewer\n"), 0, "isn't ext=, icon= or role=", 4, 0 },
    { I("OPENWITH = class:FOOB\n"), 0, "class 'FOOB' not registered", 4, 0 },
    { I("OPENWITH = TEXT ZZZZ\n"), 0, "type 'ZZZZ' not registered", 4, 0 },
    { I("OPENWITH = TOOLONG\n"), 0, "isn't a type", 4, 0 },
    { I("OPENWITH = Te t\n"), 0, "not registered", 4, 0 },
    { I("PREVIEW = TEXT\n"), 0, "PREVIEW is a type and module=FILE", 4, 0 },
    { I("PREVIEW = TEXT module=NOPE.816\n"), 0, "no such file in the bundle", 4, 0 },
    { I("PREVIEW = TEXT module=../x\n"), 0, "isn't a path inside the bundle", 4, 0 },
    { I("PREVIEW = TEXT module=/RES/PREVIEW.816\n"), 0, "isn't a path inside the bundle", 4, 0 },
    { I("PREVIEW = TEXT module=INFO\n"), 0, "not X816", 4, 0 },
    { I("PREVIEW = TEXT module=RES\n"), 0, "is a folder", 4, 0 },
    { I("TRANSLATE = TEXT BINA module=RES/PREVIEW.816\n"), 0, "TRANSLATE is a type, ->", 4, 0 },
    { I("TRANSLATE = TEXT -> ZZZZ module=RES/PREVIEW.816\n"), 0, "type 'ZZZZ' not registered", 4, 0 },
    { "NAME = Docs\nCREATOR = OODS\nCOMMAND = DOCS DOCS\n", 0, "COMMAND is the shell's name", 3, 0 },
    { "NAME = Docs\nCREATOR = OODS\nCOMMAND = TOOLONGNAME\n", 0, "COMMAND is the shell's name", 3, 0 },
    { "NAME = Docs\nCREATOR = OODS\nCOMMAND = OTHER\n", 0, "no executable OTHER.816", 3, 0 },
    { I("FUTURE = something later\n"), 0, "FUTURE isn't a key this version knows", 4, 1 },
    { I("OPENWITH = mydb class:IMAG ; private codes are anyone's\n"), 0, 0, 0, 0 },
};

static void test_bundle(void)
{
    static struct vol x;
    struct oofs_entry e;
    static char big[16385];
    uint32_t id, f;
    size_t i;
    int r;

    vol_make(&x, 8192);
    id = make_bundle(&x, OOFS_ID_ROOT, "Docs.app", info_good);
    CHECK_EQ(problems(&x, id, 0, 0), 0);
    CHECK_EQ(bc_notes, 0);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const struct bcase *c = &cases[i];
        char name[32];
        sprintf(name, c->change == 13 ? "Docs%u" : "Docs%u.app", (unsigned)i);
        id = make_bundle(&x, OOFS_ID_ROOT, name, c->info ? c->info : info_good);
        oofs_get(&x.v, id, &e);
        switch (c->change) {
        case 1: e.flags = 0; oofs_set(&x.v, id, OOFS_SET_FLAGS, &e); break;
        case 2: memset(e.type, 0, 4); oofs_set(&x.v, id, OOFS_SET_TYPE, &e); break;
        case 3: memcpy(e.type, "ZZZZ", 4); oofs_set(&x.v, id, OOFS_SET_TYPE, &e); break;
        case 4: memset(e.creator, 0, 4); oofs_set(&x.v, id, OOFS_SET_CREATOR, &e); break;
        case 5: oofs_remove(&x.v, id, T("INFO"), 4); break;
        case 6: oofs_remove(&x.v, id, T("INFO"), 4); mk(&x, id, "INFO", OOFS_KIND_FOLDER); break;
        case 7:
            memset(big, ';', sizeof big);
            put(&x, child(&x, id, "INFO"), big, sizeof big);
            break;
        case 8: oofs_remove(&x.v, id, T("DOCS.816"), 8); break;
        case 9: case 16: {
            uint32_t t = c->change == 9 ? child(&x, id, "DOCS.816") : child(&x, child(&x, id, "RES"), "PREVIEW.816");
            oofs_get(&x.v, t, &e);
            memcpy(e.type, "BINA", 4);
            oofs_set(&x.v, t, OOFS_SET_TYPE, &e);
            break;
        }
        case 10: put(&x, child(&x, id, "DOCS.816"), "", 0); break;
        case 11: oofs_remove(&x.v, id, T("DOCS.816"), 8); mk(&x, id, "DOCS.816", OOFS_KIND_FOLDER); break;
        case 12: oofs_remove(&x.v, id, T("ICONS"), 5); break;
        case 14: memcpy(e.creator, "OAMP", 4); oofs_set(&x.v, id, OOFS_SET_CREATOR, &e); break;
        case 15: id = child(&x, id, "INFO"); break;
        default: break;
        }
        bc_note = c->note;
        r = problems(&x, id, c->want, c->line);
        if (!c->want) {
            CHECK_EQ(r, 0);
        } else if (c->note) {
            CHECK_EQ(r, 0);
            CHECK(bc_found);
        } else {
            CHECK(r >= 1 && bc_found);
        }
        if (c->want && !bc_found) {
            fprintf(stderr, "bundle case %u: wanted \"%s\" on line %lu; it said:\n", (unsigned)i, c->want,
                    (unsigned long)c->line);
            bc_show = 1;
            problems(&x, id, 0, 0);
            bc_show = 0;
        }
    }
    bc_note = 0;
    /* a document bundle: no INFO needed */
    id = mk(&x, OOFS_ID_ROOT, "Level 1", OOFS_KIND_FOLDER);
    f = mk(&x, id, "map", OOFS_KIND_FILE);
    (void)f;
    oofs_get(&x.v, id, &e);
    e.flags = OOFS_FL_BUNDLE;
    memcpy(e.type, "mydc", 4);
    memcpy(e.creator, "STAX", 4);
    oofs_set(&x.v, id, OOFS_SET_FLAGS | OOFS_SET_TYPE | OOFS_SET_CREATOR, &e);
    CHECK_EQ(problems(&x, id, 0, 0), 0);
    /* the creator INFO names, for bundle -m */
    {
        uint8_t cr[4];
        id = make_bundle(&x, OOFS_ID_ROOT, "M.app", info_good);
        oofs_get(&x.v, id, &e);
        CHECK(bundle_info_creator(&x.v, &e, cr) == 0 && !memcmp(cr, "OODS", 4));
        oofs_remove(&x.v, id, T("INFO"), 4);
        CHECK_EQ(bundle_info_creator(&x.v, &e, cr), OOFS_ENOENT);
    }
    CHECK(bundle_code_problem(T("TEXT"), 't') == 0);
    CHECK(bundle_code_problem(T("mydb"), 't') == 0);
    CHECK(bundle_code_problem(T("ZIP "), 't') == 0);
    CHECK(bundle_code_problem(T("OODS"), 'c') == 0);
    CHECK(bundle_code_problem(T("IMAG"), 'k') == 0);
    CHECK(bundle_code_problem(T("TEXT"), 'c') != 0);
    CHECK(bundle_code_problem(T(" ABC"), 't') != 0);
    CHECK(bundle_code_problem(T("A BC"), 't') != 0);
    CHECK(bundle_code_problem(T("AB\001C"), 't') != 0);
    CHECK(vol_clean(&x));
    vol_free(&x);
}

int main(void)
{
    test_footer();
    test_meta();
    test_attr_checks();
    test_manifest();
    test_round_trip();
    test_hostile();
    test_bundle();
    printf("single: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
