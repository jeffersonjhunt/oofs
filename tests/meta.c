/* meta.c: F5's unit tests: metadata. The attribute stream's items (set, get, list, replace, remove; an item at the
 * size limit; each change a new copy in one run (F6), and a stream left in the overflow tree as F5 could leave one;
 * removing the last item; a full volume), types by extension (the table, a file that arrives, a rename), the flags'
 * rules (CUSTOM_ICON and ICON, BUNDLE, reserved bits, ARCHIVED, LOCKED not the library's), the dates and the change counters (point 37), and
 * fsck against damaged attribute streams and flags, with what -y repairs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oofs.h"
#include "oofs_int.h"
#include "oofs_host.h"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); checks++; if (a_ != b_) { \
    failures++; fprintf(stderr, "%s:%d: %s is %lld, not %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

#define DIE() do { fprintf(stderr, "%s:%d: a test's setup failed\n", __FILE__, __LINE__); exit(3); } while (0)

static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 16, 0, 0 } };
static int show_findings;
static uint8_t buf[200000], back[200000];

#define T(s) ((const uint8_t *)(s))

static void report(void *user, int level, const char *fmt, uint32_t a, uint32_t b)
{
    (void)user;
    if (!show_findings)
        return;
    fprintf(stderr, "  %s: ", level == OOFS_CHK_ERROR ? "error" : level == OOFS_CHK_FIXED ? "fixed" : "note");
    fprintf(stderr, fmt, (unsigned long)a, (unsigned long)b);
    fputc('\n', stderr);
}

static void make(struct oofs_ramdev *r, struct oofs *v, uint32_t sectors, uint8_t bs, uint8_t ns)
{
    struct oofs_mkfs_opts o;

    if (oofs_ramdev_init(r, sectors))
        DIE();
    oofs_init(v, &r->dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = sectors >> (bs - 9);
    o.block_shift = bs;
    o.node_shift = ns;
    o.name = T("Meta");
    o.name_length = 4;
    if (oofs_mkfs(v, &o) || oofs_mount(v, 0))
        DIE();
}

/* Unmount, check (flags), mount again: the errors found, and the repairs in *fixed. */
static uint32_t check(struct oofs *v, uint8_t flags, uint32_t *fixed, int show)
{
    struct oofs_check_result res;
    int err;

    if (v->mounted && oofs_unmount(v))
        return 9999;
    show_findings = show;
    err = oofs_check(v, flags, report, 0, &res);
    show_findings = 0;
    if (fixed)
        *fixed = res.fixed;
    if (oofs_mount(v, 0))
        return 9997;
    return err ? 9998 : res.errors;
}

static uint32_t fsck(struct oofs *v)
{
    return check(v, 0, 0, 1);
}

static uint32_t mk(struct oofs *v, uint32_t parent, const char *name, uint16_t kind)
{
    struct oofs_entry e;

    if (oofs_create(v, parent, T(name), (uint16_t)strlen(name), kind, &e))
        DIE();
    return e.id;
}

static void pattern(uint8_t *p, uint32_t n, uint32_t seed)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        p[i] = (uint8_t)(i * 7 + seed * 13 + (i >> 8));
}

static uint32_t wr(struct oofs *v, uint32_t id, uint32_t off, const uint8_t *p, uint32_t n)
{
    struct oofs_file f;
    uint32_t done = 0;
    int err = oofs_open(v, id, &f);

    if (!err)
        err = oofs_write(v, &f, off, p, n, &done);
    return err ? (uint32_t)(0x80000000UL | (uint32_t)-err) : done;
}

static int trunc0(struct oofs *v, uint32_t id)
{
    struct oofs_file f;
    int err = oofs_open(v, id, &f);

    return err ? err : oofs_truncate(v, &f, 0);
}

static struct oofs_entry ent(struct oofs *v, uint32_t id)
{
    struct oofs_entry e;

    if (oofs_get(v, id, &e))
        memset(&e, 0xEE, sizeof e);
    return e;
}

static uint32_t free_of(const struct oofs *v)
{
    return v->hdr.free_blocks + ((v->hdr.catalog_length + v->hdr.extents_length) >> v->hdr.block_shift);
}

/* An item's value as read back: its length, or 0x8000000n for error -n. */
static uint32_t get(struct oofs *v, uint32_t id, const char *tag, uint8_t *p, uint32_t cap)
{
    uint32_t len = 0;
    int err = oofs_attr_get(v, id, T(tag), p, cap, &len);

    return err ? (uint32_t)(0x80000000UL | (uint32_t)-err) : len;
}

#define ERR(e) (0x80000000UL | (uint32_t)-(e))

/* The tags in order, as one string. */
static void tags(struct oofs *v, uint32_t id, char *out)
{
    uint8_t t[4], *after = 0;
    uint32_t len;
    int n = 0;

    while (n < 400 && oofs_attr_next(v, id, after, t, &len) == 0) {
        memcpy(out + n, t, 4);
        out[n + 4] = ',';
        n += 5;
        memcpy(back + 190000, t, 4);
        after = back + 190000;
    }
    out[n] = 0;
}

/* ---- items ---- */

static void test_items(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e, d;
    char list[512];
    uint32_t dir, id, free0, len, change, dchange;

    make(&r, &v, 8192, 9, 11);
    dir = mk(&v, 1, "D", OOFS_KIND_FOLDER);
    id = mk(&v, dir, "F", OOFS_KIND_FILE);
    free0 = free_of(&v);
    CHECK_EQ(get(&v, id, "CMNT", back, 100), ERR(OOFS_ENOENT));
    tags(&v, id, list);
    CHECK(!strcmp(list, ""));

    /* added out of order, kept in order of the tags' bytes; odd and even lengths, and an empty value */
    CHECK_EQ(oofs_attr_set(&v, id, T("zeta"), "Z", 1), 0);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "a comment", 9), 0);
    CHECK_EQ(oofs_attr_set(&v, id, T("ICON"), "icon!!", 6), 0);
    CHECK_EQ(oofs_attr_set(&v, id, T("A b~"), "", 0), 0);
    tags(&v, id, list);
    CHECK(!strcmp(list, "A b~,CMNT,ICON,zeta,"));
    e = ent(&v, id);
    CHECK_EQ(e.attr_length, 8 + (8 + 0) + (8 + 10) + (8 + 6) + (8 + 2));
    CHECK_EQ(get(&v, id, "CMNT", back, 100), 9);
    CHECK(!memcmp(back, "a comment", 9));
    CHECK_EQ(get(&v, id, "A b~", back, 100), 0);
    CHECK_EQ(get(&v, id, "zeta", back, 1), 1);
    CHECK(back[0] == 'Z');
    CHECK_EQ(oofs_attr_get(&v, id, T("CMNT"), 0, 0, &len), 0);    /* the length alone */
    CHECK_EQ(len, 9);
    CHECK_EQ(get(&v, id, "CMNT", back, 8), ERR(OOFS_ERANGE));
    CHECK_EQ(oofs_attr_next(&v, id, T("ICON"), back, &len), 0);
    CHECK(!memcmp(back, "zeta", 4) && len == 1);
    CHECK_EQ(oofs_attr_next(&v, id, T("zeta"), back, &len), OOFS_ENOENT);

    /* bad tags */
    CHECK_EQ(oofs_attr_set(&v, id, T(" ABC"), "x", 1), OOFS_EINVAL);
    CHECK_EQ(oofs_attr_set(&v, id, T("AB\001C"), "x", 1), OOFS_EINVAL);
    CHECK_EQ(oofs_attr_set(&v, id, T("AB\177C"), "x", 1), OOFS_EINVAL);
    CHECK_EQ(get(&v, id, "\0\0\0\0", back, 1), ERR(OOFS_EINVAL));
    CHECK_EQ(oofs_attr_remove(&v, id, T("NONE")), OOFS_ENOENT);

    /* replaced, longer and shorter: the items after it move, and still read back */
    pattern(buf, 3000, 1);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), buf, 3000), 0);
    CHECK_EQ(get(&v, id, "CMNT", back, 5000), 3000);
    CHECK(!memcmp(back, buf, 3000));
    CHECK_EQ(get(&v, id, "ICON", back, 100), 6);
    CHECK(!memcmp(back, "icon!!", 6));
    CHECK_EQ(get(&v, id, "zeta", back, 100), 1);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "short", 5), 0);
    CHECK_EQ(get(&v, id, "CMNT", back, 100), 5);
    CHECK(!memcmp(back, "short", 5));
    CHECK_EQ(get(&v, id, "ICON", back, 100), 6);
    CHECK(!memcmp(back, "icon!!", 6));
    e = ent(&v, id);
    CHECK_EQ(e.attr_length, 8 + 8 + (8 + 6) + (8 + 6) + (8 + 2));
    CHECK_EQ(e.attr_extent.count, 1);                               /* shrunk back to one block */
    CHECK_EQ(fsck(&v), 0);

    /* a change: no modification date (the data's), ARCHIVED cleared, the parent's counter and the volume's */
    e = ent(&v, id);
    e.flags = OOFS_FL_ARCHIVED;
    e.modified = 0;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS | OOFS_SET_MODIFIED, &e), 0);
    d = ent(&v, dir);
    dchange = d.change;
    change = v.hdr.change;
    CHECK_EQ(oofs_attr_set(&v, id, T("PREV"), "p", 1), 0);
    e = ent(&v, id);
    CHECK_EQ(e.modified, 0);
    CHECK_EQ(e.flags & OOFS_FL_ARCHIVED, 0);
    CHECK_EQ(ent(&v, dir).change, dchange + 1);
    CHECK_EQ(v.hdr.change, change + 1);
    CHECK_EQ(oofs_attr_remove(&v, id, T("PREV")), 0);
    CHECK_EQ(ent(&v, dir).change, dchange + 2);
    CHECK_EQ(v.hdr.change, change + 2);
    /* a folder's own stream moves its parent's counter (the root's), not its own */
    dchange = ent(&v, dir).change;
    change = ent(&v, 1).change;
    CHECK_EQ(oofs_attr_set(&v, dir, T("CMNT"), "folder", 6), 0);
    CHECK_EQ(ent(&v, dir).change, dchange);
    CHECK_EQ(ent(&v, 1).change, change + 1);
    CHECK_EQ(oofs_attr_set(&v, 1, T("CMNT"), "the root", 8), 0);  /* the root has one too */
    CHECK_EQ(get(&v, 1, "CMNT", back, 100), 8);

    /* removed one by one: the last frees the stream */
    CHECK_EQ(oofs_attr_remove(&v, id, T("zeta")), 0);
    CHECK_EQ(oofs_attr_remove(&v, id, T("A b~")), 0);
    tags(&v, id, list);
    CHECK(!strcmp(list, "CMNT,ICON,"));
    CHECK_EQ(oofs_attr_remove(&v, id, T("CMNT")), 0);
    CHECK_EQ(oofs_attr_remove(&v, id, T("ICON")), 0);
    e = ent(&v, id);
    CHECK_EQ(e.attr_length, 0);
    CHECK_EQ(e.attr_extent.start, 0);
    CHECK_EQ(e.attr_extent.count, 0);
    CHECK_EQ(oofs_attr_remove(&v, dir, T("CMNT")), 0);
    CHECK_EQ(oofs_attr_remove(&v, 1, T("CMNT")), 0);
    CHECK_EQ(free_of(&v), free0);
    CHECK_EQ(fsck(&v), 0);

    /* read-only */
    oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "x", 1), OOFS_EROFS);
    CHECK_EQ(oofs_attr_remove(&v, id, T("CMNT")), OOFS_EROFS);
    CHECK_EQ(get(&v, id, "CMNT", back, 1), ERR(OOFS_ENOENT));
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- the size limit, the overflow tree, a full volume ---- */

static void test_limits(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    char tag[16];
    uint32_t id, other, free0, i, n, blocks;
    int err;

    make(&r, &v, 8192, 9, 11);                                      /* 4 MiB of 512-byte blocks */
    id = mk(&v, 1, "big", OOFS_KIND_FILE);
    other = mk(&v, 1, "other", OOFS_KIND_FILE);
    free0 = free_of(&v);

    /* an item at the limit, and one byte over */
    pattern(buf, OOFS_ATTR_MAX + 1, 2);
    CHECK_EQ(oofs_attr_set(&v, id, T("PREV"), buf, OOFS_ATTR_MAX + 1), OOFS_EFBIG);
    CHECK_EQ(oofs_attr_set(&v, id, T("PREV"), buf, OOFS_ATTR_MAX), 0);
    CHECK_EQ(get(&v, id, "PREV", back, sizeof back), OOFS_ATTR_MAX);
    CHECK(!memcmp(back, buf, OOFS_ATTR_MAX));
    CHECK_EQ(ent(&v, id).attr_length, 8 + 8 + OOFS_ATTR_MAX);

    /* the stream grows in turns with another file's data: each change writes the stream's new copy in one run of
     * its own (F6, point 47), so it never needs the overflow tree; every item read back */
    for (i = 0; i < 40; i++) {
        snprintf(tag, sizeof tag, "I%03u", (unsigned)i);
        pattern(buf, 700 + i, 10 + i);
        CHECK_EQ(oofs_attr_set(&v, id, T(tag), buf, 700 + i), 0);
        CHECK_EQ(wr(&v, other, ent(&v, other).data_length, buf, 600), 600);
        CHECK_EQ(ent(&v, id).attr_extent.count, (ent(&v, id).attr_length + 511) / 512);
    }
    CHECK_EQ(v.ext.records, 0);
    for (i = 0; i < 40; i++) {
        snprintf(tag, sizeof tag, "I%03u", (unsigned)i);
        pattern(buf, 700 + i, 10 + i);
        CHECK_EQ(get(&v, id, tag, back, sizeof back), 700 + i);
        CHECK(!memcmp(back, buf, 700 + i));
    }
    pattern(buf, OOFS_ATTR_MAX, 2);
    CHECK_EQ(get(&v, id, "PREV", back, sizeof back), OOFS_ATTR_MAX);
    CHECK(!memcmp(back, buf, OOFS_ATTR_MAX));
    CHECK_EQ(fsck(&v), 0);

    /* the big item removed: the stream shrinks out of the overflow tree's records it no longer needs */
    blocks = ent(&v, id).attr_length;
    CHECK_EQ(oofs_attr_remove(&v, id, T("PREV")), 0);
    CHECK(ent(&v, id).attr_length == blocks - 8 - OOFS_ATTR_MAX);
    for (i = 0; i < 40; i += 13) {
        snprintf(tag, sizeof tag, "I%03u", (unsigned)i);
        pattern(buf, 700 + i, 10 + i);
        CHECK_EQ(get(&v, id, tag, back, sizeof back), 700 + i);
        CHECK(!memcmp(back, buf, 700 + i));
    }
    CHECK_EQ(fsck(&v), 0);
    for (i = 0; i < 40; i++) {
        snprintf(tag, sizeof tag, "I%03u", (unsigned)i);
        CHECK_EQ(oofs_attr_remove(&v, id, T(tag)), 0);
    }
    CHECK_EQ(ent(&v, id).attr_length, 0);
    CHECK_EQ(oofs_remove(&v, 1, T("other"), 5), 0);
    CHECK_EQ(v.ext.records, 0);
    CHECK_EQ(free_of(&v), free0 + 0);
    CHECK_EQ(fsck(&v), 0);

    /* items moved by more than a node buffer at a time, down and up, past the new length's sector (the model
     * test found a move down zeroing bytes it had still to move) */
    pattern(buf, 20001, 7);
    CHECK_EQ(oofs_attr_set(&v, id, T("BBBB"), buf, 20001), 0);
    CHECK_EQ(oofs_attr_set(&v, id, T("AAAA"), "front", 5), 0);
    CHECK_EQ(oofs_attr_remove(&v, id, T("AAAA")), 0);
    CHECK_EQ(get(&v, id, "BBBB", back, sizeof back), 20001);
    CHECK(!memcmp(back, buf, 20001));
    CHECK_EQ(oofs_attr_set(&v, id, T("AAAA"), buf + 5, 300), 0);
    CHECK_EQ(oofs_attr_set(&v, id, T("AAAA"), "x", 1), 0);
    CHECK_EQ(get(&v, id, "BBBB", back, sizeof back), 20001);
    CHECK(!memcmp(back, buf, 20001));
    CHECK_EQ(oofs_attr_remove(&v, id, T("AAAA")), 0);
    CHECK_EQ(oofs_attr_remove(&v, id, T("BBBB")), 0);
    /* the root's stream in the overflow tree (written raw, a piece at a time between another file's data, as a
     * stream F5 wrote may be): fsck keeps its overflow records as the root's, and a change's new copy frees them */
    {
        struct oofs_file f;
        uint32_t at = 8, done;
        CHECK_EQ(oofs_open_fork(&v, 1, OOFS_FORK_ATTR, &f), 0);
        memcpy(buf, "OOAT\0\0\6\0", 8);
        CHECK_EQ(oofs_write(&v, &f, 0, buf, 8, &done), 0);
        for (i = 0; i < 6; i++) {
            snprintf(tag, sizeof tag, "R%03u", (unsigned)i);
            memcpy(buf, tag, 4);
            buf[4] = 900 & 0xFF;
            buf[5] = 900 >> 8;
            buf[6] = buf[7] = 0;
            pattern(buf + 8, 900, 20 + i);
            CHECK_EQ(oofs_write(&v, &f, at, buf, 908, &done), 0);
            at += 908;
            CHECK_EQ(wr(&v, id, 0, buf, 600 * (i + 1)), 600 * (i + 1));
        }
    }
    CHECK(ent(&v, 1).attr_extent.count < ent(&v, 1).attr_length / 512);
    CHECK(v.ext.records >= 1);
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, 0, 1), 0);
    for (i = 0; i < 6; i++) {
        snprintf(tag, sizeof tag, "R%03u", (unsigned)i);
        pattern(buf, 900, 20 + i);
        CHECK_EQ(get(&v, 1, tag, back, sizeof back), 900);
        CHECK(!memcmp(back, buf, 900));
        CHECK_EQ(oofs_attr_remove(&v, 1, T(tag)), 0);
    }
    CHECK_EQ(trunc0(&v, id), 0);

    /* a full volume: the set that doesn't fit changes nothing */
    other = mk(&v, 1, "filler", OOFS_KIND_FILE);
    CHECK_EQ(oofs_attr_set(&v, id, T("KEEP"), "kept", 4), 0);
    n = v.hdr.free_blocks;
    memset(buf, 0x55, 512);
    for (i = 0; i + 1 < n; i++)
        if (wr(&v, other, ent(&v, other).data_length, buf, 512) != 512)
            break;
    e = ent(&v, id);
    pattern(buf, 4000, 3);
    err = oofs_attr_set(&v, id, T("MORE"), buf, 4000);
    CHECK_EQ(err, OOFS_ENOSPC);
    CHECK_EQ(ent(&v, id).attr_length, e.attr_length);
    CHECK_EQ(get(&v, id, "KEEP", back, 10), 4);
    CHECK(!memcmp(back, "kept", 4));
    CHECK_EQ(get(&v, id, "MORE", back, 10), ERR(OOFS_ENOENT));
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- types by extension ---- */

static int by_ext(const char *name, const char *type)
{
    uint8_t t[4], c[4];

    oofs_type_by_ext(T(name), (uint16_t)strlen(name), t, c);
    return !memcmp(t, type, 4) && oofs_code_none(c);
}

static void test_types(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    uint32_t id, dir, change;
    uint8_t t[4], c[4];

    CHECK(by_ext("notes.txt", "TEXT"));
    CHECK(by_ext("NOTES.TXT", "TEXT"));
    CHECK(by_ext("Notes.Txt", "TEXT"));
    CHECK(by_ext("main.c", "TEXT"));
    CHECK(by_ext("photo.jpeg", "JPEG"));
    CHECK(by_ext("photo.JPG", "JPEG"));
    CHECK(by_ext("pic.png", "PNGf"));
    CHECK(by_ext("song.sid", "SIDF"));
    CHECK(by_ext("old.com", "OCOM"));
    CHECK(by_ext("prog.816", "X816"));
    CHECK(by_ext("a.tar.zip", "ZIP "));
    CHECK(by_ext("noext", "BINA"));
    CHECK(by_ext(".profile", "BINA"));                       /* a leading dot is no extension */
    CHECK(by_ext("..txt", "TEXT"));
    CHECK(by_ext("trailing.", "BINA"));
    CHECK(by_ext("x.toolonger", "BINA"));                    /* 9 characters */
    CHECK(by_ext("x.tx-t", "BINA"));
    CHECK(by_ext("x.t\xe9xt", "BINA"));
    CHECK(by_ext("x.unknown", "BINA"));
    CHECK_EQ(oofs_type_by_ext(T("a.txt"), 5, t, c), 1);
    CHECK_EQ(oofs_type_by_ext(T("a.dat"), 5, t, c), 0);
    CHECK(oofs_code_none(T("    ")) && oofs_code_none(T("\0\0\0\0")) && !oofs_code_none(T("BINA")));

    make(&r, &v, 8192, 10, 12);
    dir = mk(&v, 1, "Docs.txt", OOFS_KIND_FOLDER);
    id = mk(&v, dir, "Read Me.TXT", OOFS_KIND_FILE);
    CHECK(oofs_code_none(ent(&v, id).type));                /* the library's create sets none */

    /* arriving: the extension's type; a folder none; a file that has a type keeps it */
    change = ent(&v, dir).change;
    CHECK_EQ(oofs_type_arrived(&v, id), 0);
    e = ent(&v, id);
    CHECK(!memcmp(e.type, "TEXT", 4) && oofs_code_none(e.creator));
    CHECK_EQ(ent(&v, dir).change, change + 1);
    CHECK_EQ(oofs_type_arrived(&v, dir), 0);
    CHECK(oofs_code_none(ent(&v, dir).type));
    memcpy(e.type, "mydb", 4);
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_TYPE, &e), 0);
    CHECK_EQ(oofs_type_arrived(&v, id), 0);
    CHECK(!memcmp(ent(&v, id).type, "mydb", 4));

    /* renamed: a type given is kept */
    CHECK_EQ(oofs_rename(&v, dir, T("Read Me.TXT"), 11, dir, T("Read Me.png"), 11), 0);
    CHECK_EQ(oofs_type_renamed(&v, id, T("Read Me.TXT"), 11), 0);
    CHECK(!memcmp(ent(&v, id).type, "mydb", 4));
    /* a type the old extension gave follows the new one: a temporary name saved over, as editors do */
    id = mk(&v, dir, "x.tmp", OOFS_KIND_FILE);
    CHECK_EQ(oofs_type_arrived(&v, id), 0);
    CHECK(!memcmp(ent(&v, id).type, "BINA", 4));
    CHECK_EQ(oofs_rename(&v, dir, T("x.tmp"), 5, dir, T("Tune.SID"), 8), 0);
    CHECK_EQ(oofs_type_renamed(&v, id, T("x.tmp"), 5), 0);
    CHECK(!memcmp(ent(&v, id).type, "SIDF", 4));
    CHECK_EQ(oofs_rename(&v, dir, T("Tune.SID"), 8, 1, T("tune.txt"), 8), 0);
    CHECK_EQ(oofs_type_renamed(&v, id, T("Tune.SID"), 8), 0);
    CHECK(!memcmp(ent(&v, id).type, "TEXT", 4));
    /* a creator set means the type was given: kept */
    e = ent(&v, id);
    memcpy(e.creator, "OAMP", 4);
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_CREATOR, &e), 0);
    CHECK_EQ(oofs_rename(&v, 1, T("tune.txt"), 8, 1, T("tune.mod"), 8), 0);
    CHECK_EQ(oofs_type_renamed(&v, id, T("tune.txt"), 8), 0);
    CHECK(!memcmp(ent(&v, id).type, "TEXT", 4));
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- the flags, the dates and the counters ---- */

static void test_flags(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e, d;
    struct oofs_tm tm = { 1999, 12, 31, 23, 59, 58 };
    uint32_t dir, sub, id, when, change, dchange, schange;

    make(&r, &v, 8192, 10, 11);
    dir = mk(&v, 1, "D", OOFS_KIND_FOLDER);
    sub = mk(&v, 1, "S", OOFS_KIND_FOLDER);
    id = mk(&v, dir, "F", OOFS_KIND_FILE);
    e = ent(&v, id);

    /* CUSTOM_ICON only with an ICON item; removing ICON clears it */
    e.flags = OOFS_FL_CUSTOM_ICON;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), OOFS_EINVAL);
    CHECK_EQ(oofs_attr_set(&v, id, T("ICON"), "pixels", 6), 0);
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), 0);
    CHECK_EQ(ent(&v, id).flags, OOFS_FL_CUSTOM_ICON);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "c", 1), 0);
    CHECK_EQ(oofs_attr_remove(&v, id, T("CMNT")), 0);
    CHECK_EQ(ent(&v, id).flags, OOFS_FL_CUSTOM_ICON);       /* another item's removal: kept */
    CHECK_EQ(oofs_attr_remove(&v, id, T("ICON")), 0);
    CHECK_EQ(ent(&v, id).flags, 0);

    /* reserved bits; BUNDLE a folder's only */
    e.flags = 0x0040;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), OOFS_EINVAL);
    e.flags = 0x8000;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), OOFS_EINVAL);
    e.flags = OOFS_FL_BUNDLE;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), OOFS_EINVAL);
    d = ent(&v, dir);
    d.flags = OOFS_FL_BUNDLE | OOFS_FL_HIDDEN | OOFS_FL_SYSTEM;
    CHECK_EQ(oofs_set(&v, dir, OOFS_SET_FLAGS, &d), 0);

    /* ARCHIVED: cleared by the data's change and the attribute stream's, not by metadata's */
    e = ent(&v, id);
    e.flags = OOFS_FL_ARCHIVED | OOFS_FL_HIDDEN;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), 0);
    memcpy(e.type, "TEXT", 4);
    memset(e.finder, 7, 32);
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_TYPE | OOFS_SET_FINDER, &e), 0);
    CHECK_EQ(ent(&v, id).flags, OOFS_FL_ARCHIVED | OOFS_FL_HIDDEN);
    CHECK_EQ(wr(&v, id, 0, T("data"), 4), 4);
    CHECK_EQ(ent(&v, id).flags, OOFS_FL_HIDDEN);
    e.flags = OOFS_FL_ARCHIVED;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), 0);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "c", 1), 0);
    CHECK_EQ(ent(&v, id).flags, 0);

    /* LOCKED is the driver's to enforce (point 38): the library writes a locked file */
    e.flags = OOFS_FL_LOCKED;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_FLAGS, &e), 0);
    CHECK_EQ(wr(&v, id, 4, T("more"), 4), 4);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "locked", 6), 0);
    CHECK_EQ(ent(&v, id).flags, OOFS_FL_LOCKED);

    /* Finder info: kept as given */
    e = ent(&v, id);
    CHECK(e.finder[0] == 7 && e.finder[31] == 7);

    /* the dates: created and the rest as set; a write sets modified, an item doesn't */
    oofs_date_pack(&tm, &when);
    e.created = when;
    e.modified = when;
    e.accessed = when;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_CREATED | OOFS_SET_MODIFIED | OOFS_SET_ACCESSED, &e), 0);
    e = ent(&v, id);
    CHECK(e.created == when && e.modified == when && e.accessed == when);
    CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "again", 5), 0);
    CHECK_EQ(ent(&v, id).modified, when);
    CHECK_EQ(wr(&v, id, 0, T("x"), 1), 1);
    e = ent(&v, id);
    CHECK(e.modified != when && e.created == when);
    e.created = 0x00200000UL;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_CREATED, &e), OOFS_ERANGE);

    /* the counters (point 37): a listing's field moves the parent's and the volume's; the access date neither */
    change = v.hdr.change;
    dchange = ent(&v, dir).change;
    e = ent(&v, id);
    e.accessed = when;
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_ACCESSED, &e), 0);
    CHECK_EQ(v.hdr.change, change);
    CHECK_EQ(ent(&v, dir).change, dchange);
    memcpy(e.creator, "OODS", 4);
    CHECK_EQ(oofs_set(&v, id, OOFS_SET_CREATOR, &e), 0);
    CHECK_EQ(v.hdr.change, change + 1);
    CHECK_EQ(ent(&v, dir).change, dchange + 1);
    /* a move: both folders' */
    schange = ent(&v, sub).change;
    CHECK_EQ(oofs_rename(&v, dir, T("F"), 1, sub, T("G"), 1), 0);
    CHECK_EQ(ent(&v, dir).change, dchange + 2);
    CHECK_EQ(ent(&v, sub).change, schange + 1);
    CHECK_EQ(v.hdr.change, change + 2);
    /* a truncate to the length it has, or a write of nothing: no change */
    {
        struct oofs_file f;
        uint32_t done;
        CHECK_EQ(oofs_open(&v, id, &f), 0);
        CHECK_EQ(oofs_truncate(&v, &f, f.length), 0);
        CHECK_EQ(oofs_write(&v, &f, 0, buf, 0, &done), 0);
    }
    CHECK_EQ(ent(&v, sub).change, schange + 1);
    CHECK_EQ(v.hdr.change, change + 2);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- fsck ---- */

/* The device's bytes of id's record's fields (after its key); the node must be contiguous on the device. */
static uint8_t *raw_fields(struct oofs *v, struct oofs_ramdev *r, uint32_t id)
{
    uint8_t *rec, *d;
    uint32_t lba, run;

    if (oofs_cat_find(v, id, &rec, &d) || oofs_node_lba(v, &v->cat, v->path[0].node, 0, &lba, &run))
        DIE();
    return r->data + (size_t)lba * 512 + (size_t)(d - v->node);
}

/* The device's bytes of id's attribute stream, from its first block (its first extent's). */
static uint8_t *raw_attr(struct oofs *v, struct oofs_ramdev *r, uint32_t id)
{
    struct oofs_entry e = ent(v, id);

    return r->data + ((size_t)e.attr_extent.start << v->hdr.block_shift);
}

static void test_fsck(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    uint32_t a, b, c, d, f, ic, frag, free0, fixed;
    uint8_t *p;
    int i;

    make(&r, &v, 8192, 9, 11);
    a = mk(&v, 1, "count", OOFS_KIND_FILE);
    b = mk(&v, 1, "magic", OOFS_KIND_FILE);
    c = mk(&v, 1, "order", OOFS_KIND_FILE);
    d = mk(&v, 1, "pad", OOFS_KIND_FILE);
    f = mk(&v, 1, "empty", OOFS_KIND_FILE);
    ic = mk(&v, 1, "icon", OOFS_KIND_FILE);
    frag = mk(&v, 1, "frag", OOFS_KIND_FILE);
    for (i = 0; i < 6; i++) {
        uint32_t id = i == 0 ? a : i == 1 ? b : i == 2 ? c : i == 3 ? d : i == 4 ? f : ic;
        CHECK_EQ(oofs_attr_set(&v, id, T("CMNT"), "abc", 3), 0);
        CHECK_EQ(oofs_attr_set(&v, id, T("ICON"), "i", 1), 0);
    }
    e = ent(&v, ic);
    e.flags = OOFS_FL_CUSTOM_ICON;
    CHECK_EQ(oofs_set(&v, ic, OOFS_SET_FLAGS, &e), 0);
    /* a stream in the overflow tree, which -y drops with its overflow records */
    pattern(buf, 700, 5);
    for (i = 0; i < 6; i++) {
        char tag[16];
        snprintf(tag, sizeof tag, "T%03d", i);
        CHECK_EQ(oofs_attr_set(&v, frag, T(tag), buf, 700), 0);
        CHECK_EQ(wr(&v, a, 0, buf, 600 * (uint32_t)(i + 1)), 600 * (uint32_t)(i + 1));
    }
    CHECK(v.ext.records >= 1);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    free0 = free_of(&v);

    /* the damage, on the device */
    p = raw_attr(&v, &r, a);
    oofs_put16le(p + 6, 5);                                 /* the count */
    p = raw_attr(&v, &r, b);
    p[0] = 'X';                                             /* the magic */
    p = raw_attr(&v, &r, c);
    memcpy(p + 8, "JUNK", 4);                               /* the order: JUNK after ICON */
    p = raw_attr(&v, &r, d);
    p[8 + 8 + 3] = 1;                                       /* CMNT's pad */
    p = raw_attr(&v, &r, frag);
    oofs_put32le(p + 12, 0x7FFFFFFFUL);                     /* an item's length past the stream */
    oofs_unmount(&v);
    CHECK_EQ(check(&v, 0, 0, 0), 5);
    /* the library refuses the damaged streams, and reads the sound */
    CHECK_EQ(get(&v, b, "CMNT", back, 10), ERR(OOFS_ECORRUPT));
    CHECK_EQ(oofs_attr_set(&v, a, T("NEW "), "x", 1), OOFS_ECORRUPT);
    CHECK_EQ(oofs_attr_remove(&v, c, T("CMNT")), OOFS_ECORRUPT);
    CHECK_EQ(get(&v, f, "CMNT", back, 10), 3);

    /* -y: the count set; the others dropped, their blocks and overflow records freed by the passes after; the
     * sound streams kept */
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, &fixed, 0), 0);
    CHECK(fixed >= 5);
    CHECK_EQ(get(&v, a, "CMNT", back, 10), 3);
    CHECK_EQ(get(&v, a, "ICON", back, 10), 1);
    CHECK_EQ(ent(&v, b).attr_length, 0);
    CHECK_EQ(ent(&v, frag).attr_length, 0);
    CHECK_EQ(ent(&v, c).attr_length, 0);
    CHECK_EQ(ent(&v, d).attr_length, 0);
    CHECK_EQ(ent(&v, ic).flags, OOFS_FL_CUSTOM_ICON);
    CHECK_EQ(get(&v, ic, "ICON", back, 10), 1);
    {
        struct oofs_extent x[OOFS_HDR_EXTENTS];
        uint32_t pos;
        CHECK_EQ(oofs_ext_floor(&v, frag, OOFS_FORK_ATTR, OOFS_POS_LAST, &pos, x), OOFS_ENOENT);
    }
    CHECK(free_of(&v) > free0);
    CHECK_EQ(fsck(&v), 0);

    /* CUSTOM_ICON with no ICON, the stream otherwise sound: the flag cleared */
    CHECK_EQ(oofs_attr_set(&v, f, T("ICON"), "i", 1), 0);
    e = ent(&v, f);
    e.flags = OOFS_FL_CUSTOM_ICON;
    CHECK_EQ(oofs_set(&v, f, OOFS_SET_FLAGS, &e), 0);
    oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    p = raw_attr(&v, &r, f);
    memcpy(p + 8 + 12, "IC0N", 4);                          /* still sorted after CMNT: a sound stream */
    oofs_unmount(&v);
    CHECK_EQ(check(&v, 0, 0, 0), 1);
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, &fixed, 0), 0);
    CHECK_EQ(fixed, 1);
    CHECK_EQ(ent(&v, f).flags, 0);
    CHECK_EQ(get(&v, f, "IC0N", back, 10), 1);
    CHECK_EQ(fsck(&v), 0);
    /* flags that can't be: a reserved bit, BUNDLE on a file; -y clears them and keeps the rest */
    oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    oofs_put16le(raw_fields(&v, &r, a) + 2, OOFS_FL_HIDDEN | 0x0100);
    oofs_put16le(raw_fields(&v, &r, b) + 2, OOFS_FL_BUNDLE | OOFS_FL_LOCKED);
    oofs_put16le(raw_fields(&v, &r, 1) + 2, 0x8000 | OOFS_FL_BUNDLE);   /* the root: a folder, BUNDLE allowed */
    oofs_unmount(&v);
    CHECK_EQ(check(&v, 0, 0, 0), 3);
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, &fixed, 0), 0);
    CHECK_EQ(fixed, 3);
    CHECK_EQ(ent(&v, a).flags, OOFS_FL_HIDDEN);
    CHECK_EQ(ent(&v, b).flags, OOFS_FL_LOCKED);
    CHECK_EQ(ent(&v, 1).flags, OOFS_FL_BUNDLE);
    CHECK_EQ(fsck(&v), 0);
    /* an empty stream (a header and no item) is no stream: dropped */
    oofs_unmount(&v);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    {
        struct oofs_file fl;
        uint32_t done;
        CHECK_EQ(oofs_open_fork(&v, d, OOFS_FORK_ATTR, &fl), 0);
        CHECK_EQ(oofs_write(&v, &fl, 0, T("OOAT\0\0\0\0"), 8, &done), 0);
    }
    CHECK_EQ(check(&v, 0, 0, 0), 1);
    CHECK_EQ(check(&v, OOFS_CHK_REPAIR, &fixed, 0), 0);
    CHECK_EQ(ent(&v, d).attr_length, 0);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

int main(void)
{
    test_items();
    test_limits();
    test_types();
    test_flags();
    test_fsck();
    printf("meta: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
