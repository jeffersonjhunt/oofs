/* btree.c: F2's unit tests: the node layer, the B-tree at its edges (splits at the root, the depth growing and
 * shrinking, merges, borrowing, the least key, the largest records at every node size), a tree growing (in place,
 * into more extents, past the header's 8, map nodes), the catalog's calls, and fsck's catalog checks against
 * damage. On the RAM device. */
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

static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock fixed_clock = { 1, { 2026, 12, 3, 14, 30, 58 } };
static int show_findings;

static void report(void *user, int level, const char *fmt, uint32_t a, uint32_t b)
{
    (void)user;
    if (!show_findings)
        return;
    fprintf(stderr, "  %s: ", level == OOFS_CHK_ERROR ? "error" : level == OOFS_CHK_FIXED ? "fixed" : "note");
    fprintf(stderr, fmt, (unsigned long)a, (unsigned long)b);
    fputc('\n', stderr);
}

/* A volume of sectors on r, made and mounted read-write. */
static void make(struct oofs_ramdev *r, struct oofs *v, uint32_t sectors, uint8_t bs, uint8_t ns)
{
    struct oofs_mkfs_opts o;

    if (oofs_ramdev_init(r, sectors))
        abort();
    oofs_init(v, &r->dev, oofs_hostclock, &fixed_clock, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = sectors >> (bs - 9);
    o.block_shift = bs;
    o.node_shift = ns;
    o.log_nodes = 0;
    o.name = (const uint8_t *)"Unit";
    o.name_length = 4;
    if (oofs_mkfs(v, &o) || oofs_mount(v, 0))
        abort();
}

/* Unmount, check (no repair, findings shown), mount again: the errors found. */
static uint32_t fsck(struct oofs *v)
{
    struct oofs_check_result res;
    int err;

    if (oofs_unmount(v))
        return 9999;
    show_findings = 1;
    err = oofs_check(v, 0, report, 0, &res);
    show_findings = 0;
    if (err || oofs_mount(v, 0))
        return 9998;
    return res.errors;
}

/* The walk of one tree, mounted, without the volume's other checks: its errors. */
static uint32_t walk(struct oofs *v, struct oofs_tree *t)
{
    struct oofs_chk c;
    struct oofs_check_result res;

    memset(&c, 0, sizeof c);
    memset(&res, 0, sizeof res);
    c.v = v;
    c.r = &res;
    c.report = report;
    show_findings = 1;
    oofs_walk_tree(&c, t);
    show_findings = 0;
    return res.errors;
}

/* A name of len characters, unique by i. */
static uint16_t mkname(uint8_t *b, uint32_t i, uint16_t len)
{
    uint16_t k;

    for (k = 0; k < len; k++)
        b[k] = (uint8_t)('a' + (k * 7 + i) % 26);
    for (k = 0; k < 8 && k < len; k++) {
        b[len - 1 - k] = (uint8_t)('0' + i % 10);
        i /= 10;
    }
    return len;
}

static int create(struct oofs *v, uint32_t parent, const char *name, uint16_t kind, struct oofs_entry *e)
{
    return oofs_create(v, parent, (const uint8_t *)name, (uint16_t)strlen(name), kind, e);
}

static int lookup(struct oofs *v, uint32_t parent, const char *name, struct oofs_entry *e)
{
    return oofs_lookup(v, parent, (const uint8_t *)name, (uint16_t)strlen(name), e);
}

static int resolve(struct oofs *v, const char *path, struct oofs_entry *e)
{
    return oofs_resolve(v, (const uint8_t *)path, (uint16_t)strlen(path), e);
}

static int rename_(struct oofs *v, uint32_t p, const char *a, uint32_t q, const char *b)
{
    return oofs_rename(v, p, (const uint8_t *)a, (uint16_t)strlen(a), q, (const uint8_t *)b, (uint16_t)strlen(b));
}

static int remove_(struct oofs *v, uint32_t p, const char *a)
{
    return oofs_remove(v, p, (const uint8_t *)a, (uint16_t)strlen(a));
}

static int same_name(const struct oofs_entry *e, const char *s)
{
    return e->name_length == strlen(s) && memcmp(e->name, s, e->name_length) == 0;
}

/* ---- the node layer ---- */
static void test_nodes(void)
{
    static uint8_t b[OOFS_NODE_MAX], c[OOFS_NODE_MAX];
    uint8_t rec[400];
    uint16_t N, i, n, room;
    int ns;

    for (ns = 11; ns <= 13; ns++) {
        N = (uint16_t)(1u << ns);
        oofs_nd_init(b, N, OOFS_NK_LEAF, 1);
        CHECK(oofs_nd_valid(b, N));
        CHECK_EQ(oofs_nd_count(b), 0);
        CHECK_EQ(oofs_nd_room(b, N), N - 18);
        CHECK_EQ(oofs_nd_used(b, N), 0);
        /* the largest record, as many as fit: 5, 10 and 20 (format.md, "Record and node sizes") */
        memset(rec, 0x11, sizeof rec);
        n = 0;
        while (oofs_nd_insert(b, N, n, rec, OOFS_REC_MAX) == 0)
            n++;
        CHECK_EQ(n, N == 2048 ? 5 : N == 4096 ? 10 : 20);
        CHECK(oofs_nd_valid(b, N));
        room = oofs_nd_room(b, N);
        CHECK_EQ(oofs_nd_insert(b, N, 0, rec, room), OOFS_ENOSPC);       /* its offset doesn't fit too */
        CHECK_EQ(oofs_nd_insert(b, N, 0, rec, (uint16_t)(room - 2)), 0);
        CHECK_EQ(oofs_nd_room(b, N), 0);
        CHECK_EQ(oofs_nd_insert(b, N, 0, rec, 3), OOFS_EINVAL);
        /* records keep their order through inserts and removes, and the free space stays zero */
        oofs_nd_init(b, N, OOFS_NK_LEAF, 1);
        for (i = 0; i < 20; i++) {
            memset(rec, i, 10 + 2 * i);
            CHECK_EQ(oofs_nd_insert(b, N, (uint16_t)(i / 2), rec, (uint16_t)(10 + 2 * i)), 0);
        }
        CHECK(oofs_nd_valid(b, N));
        CHECK_EQ(oofs_nd_count(b), 20);
        oofs_nd_remove(b, N, 0);
        oofs_nd_remove(b, N, 18);
        oofs_nd_remove(b, N, 7);
        CHECK_EQ(oofs_nd_count(b), 17);
        CHECK(oofs_nd_valid(b, N));
        room = oofs_nd_room(b, N);
        for (i = 0; i < room; i++)
            if (b[oofs_nd_off(b, N, 17) + i])
                break;
        CHECK_EQ(i, room);
        for (i = 0; i < 17; i++) {
            uint8_t *r = oofs_nd_rec(b, N, i);
            CHECK_EQ(oofs_nd_len(b, N, i), 10 + 2 * r[0]);
            CHECK(r[0] == r[oofs_nd_len(b, N, i) - 1]);
        }
        /* a range moved to another node, between its records, and back */
        oofs_nd_init(c, N, OOFS_NK_LEAF, 1);
        memset(rec, 0xEE, 30);
        oofs_nd_insert(c, N, 0, rec, 30);
        oofs_nd_insert(c, N, 1, rec, 30);
        n = oofs_nd_rec(b, N, 5)[0];
        oofs_nd_move(b, 5, 6, c, 1, N);
        CHECK_EQ(oofs_nd_count(b), 11);
        CHECK_EQ(oofs_nd_count(c), 8);
        CHECK(oofs_nd_valid(b, N) && oofs_nd_valid(c, N));
        CHECK_EQ(oofs_nd_rec(c, N, 0)[0], 0xEE);
        CHECK_EQ(oofs_nd_rec(c, N, 1)[0], n);
        CHECK_EQ(oofs_nd_rec(c, N, 7)[0], 0xEE);
        oofs_nd_move(c, 1, 6, b, 5, N);
        CHECK_EQ(oofs_nd_count(b), 17);
        CHECK_EQ(oofs_nd_count(c), 2);
        CHECK_EQ(oofs_nd_rec(b, N, 5)[0], n);
        CHECK(oofs_nd_valid(b, N) && oofs_nd_valid(c, N));
        room = oofs_nd_room(c, N);
        for (i = 0; i < room; i++)
            if (c[oofs_nd_off(c, N, 2) + i])
                break;
        CHECK_EQ(i, room);
        /* a broken offset is caught */
        oofs_put16le(b + N - 4, 15);
        CHECK(!oofs_nd_valid(b, N));
    }
}

/* ---- the B-tree, white box, on the extents tree: 74-byte records with fixed keys ---- */
static void ext_rec(uint8_t *r, uint32_t pos)
{
    memset(r, 0, 74);
    oofs_put32le(r, 100);
    oofs_put32le(r + 6, pos);
    oofs_put32le(r + 10, pos);
}

/* The leaves' record counts, from first_leaf. */
static uint32_t leaves(struct oofs *v, struct oofs_tree *t, uint16_t *counts, int max)
{
    uint32_t k = t->first_leaf, n = 0;

    while (k && (int)n < max) {
        if (oofs_bt_read(v, t, k, v->node, 1))
            return 0;
        counts[n++] = oofs_nd_count(v->node);
        k = oofs_get32le(v->node);
    }
    return n;
}

static void test_btree_edges(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    uint8_t rec[74], key[74], *rr;
    uint16_t counts[8], len;
    uint32_t i, n;
    int k;

    /* 2 KiB nodes: a leaf holds 26 of these, and its minimum is 13 */
    make(&r, &v, 16384, 10, 11);
    CHECK_EQ(v.ext.root, 0);
    for (i = 0; i < 26; i++) {
        ext_rec(rec, 1000 + 10 * i);
        CHECK_EQ(oofs_bt_insert(&v, &v.ext, rec, 74), 0);
    }
    CHECK_EQ(v.ext.depth, 1);
    ext_rec(rec, 1000);
    CHECK_EQ(oofs_bt_insert(&v, &v.ext, rec, 74), OOFS_EEXIST);
    /* the 27th splits the root: two leaves, 13 and 14, under a new root */
    ext_rec(rec, 1000 + 10 * 26);
    CHECK_EQ(oofs_bt_insert(&v, &v.ext, rec, 74), 0);
    CHECK_EQ(v.ext.depth, 2);
    CHECK_EQ(leaves(&v, &v.ext, counts, 8), 2);
    CHECK(counts[0] == 13 && counts[1] == 14);
    CHECK_EQ(walk(&v, &v.ext), 0);
    /* the left leaf filled; the right taken under its minimum: they can't merge, so they share (a borrow) */
    for (i = 0; i < 13; i++) {
        ext_rec(rec, 1005 + 10 * i);
        CHECK_EQ(oofs_bt_insert(&v, &v.ext, rec, 74), 0);
    }
    CHECK_EQ(leaves(&v, &v.ext, counts, 8), 2);
    CHECK(counts[0] == 26 && counts[1] == 14);
    for (i = 0; i < 2; i++) {
        ext_rec(key, 1000 + 10 * (26 - i));
        CHECK_EQ(oofs_bt_delete(&v, &v.ext, key), 0);
    }
    CHECK_EQ(leaves(&v, &v.ext, counts, 8), 2);
    CHECK(counts[0] + counts[1] == 38 && counts[0] == 19 && counts[1] == 19);
    CHECK_EQ(walk(&v, &v.ext), 0);
    /* taken down from the top until the two fit in one: a merge, and the root goes */
    for (k = 24; k >= 0 && v.ext.depth > 1; k--) {
        ext_rec(key, 1000 + 10 * (uint32_t)k);
        CHECK_EQ(oofs_bt_delete(&v, &v.ext, key), 0);
    }
    CHECK_EQ(v.ext.depth, 1);
    CHECK(v.ext.records <= 26 && v.ext.records >= 20);
    CHECK_EQ(walk(&v, &v.ext), 0);
    CHECK_EQ(oofs_bt_delete(&v, &v.ext, key), OOFS_ENOENT);
    /* the rest deleted: the tree is empty and its nodes all free */
    while (v.ext.root) {
        memset(key, 0, sizeof key);
        CHECK_EQ(oofs_bt_next(&v, &v.ext, key, v.node, &rr, &len), 0);
        memcpy(key, rr, 10);
        CHECK_EQ(oofs_bt_delete(&v, &v.ext, key), 0);
    }
    CHECK_EQ(v.ext.records, 0);
    memset(key, 0, sizeof key);
    CHECK_EQ(oofs_bt_next(&v, &v.ext, key, v.node, &rr, &len), OOFS_ENOENT);

    /* the least key: each insert a new least, to depth 3; then the least deleted each time, to empty */
    for (i = 0; i < 4000; i++) {
        ext_rec(rec, 1000000 - i);
        if (oofs_bt_insert(&v, &v.ext, rec, 74))
            break;
    }
    CHECK_EQ(i, 4000);
    CHECK_EQ(v.ext.depth, 3);
    CHECK_EQ(walk(&v, &v.ext), 0);
    n = v.ext.records;
    for (i = 0; i < n; i++) {
        memset(key, 0, sizeof key);
        if (oofs_bt_next(&v, &v.ext, key, v.node, &rr, &len))
            break;
        memcpy(key, rr, 10);
        if (oofs_bt_delete(&v, &v.ext, key))
            break;
        if (i % 500 == 0 && walk(&v, &v.ext))
            break;
    }
    CHECK_EQ(i, n);
    CHECK_EQ(v.ext.root, 0);
    CHECK_EQ(v.ext.depth, 0);
    CHECK_EQ(v.ext.free_nodes, v.ext.nodes - 1);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- the catalog's calls ---- */
static void test_catalog(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e, f, g;
    uint32_t docs, ecole, change, date;
    int n;

    make(&r, &v, 4096, 10, 12);
    oofs_date_pack(&fixed_clock.tm, &date);
    CHECK_EQ(oofs_get(&v, OOFS_ID_ROOT, &e), 0);
    CHECK(e.kind == OOFS_KIND_FOLDER && e.id == 1 && e.parent == 0 && e.name_length == 0 && e.entries == 0);
    CHECK_EQ(e.change, 1);
    CHECK_EQ(resolve(&v, "/", &e), 0);
    CHECK_EQ(e.id, 1);

    /* create: the name as typed, folded for the key */
    CHECK_EQ(create(&v, 1, "Documents", OOFS_KIND_FOLDER, &e), 0);
    docs = e.id;
    CHECK_EQ(docs, 16);
    CHECK(e.created == date && e.modified == date && e.accessed == date && e.change == 1);
    CHECK_EQ(create(&v, 1, "DOCUMENTS", OOFS_KIND_FILE, 0), OOFS_EEXIST);     /* differs only by case */
    CHECK_EQ(create(&v, 1, "documents", OOFS_KIND_FOLDER, 0), OOFS_EEXIST);
    CHECK_EQ(create(&v, docs, "\xC9" "cole", OOFS_KIND_FOLDER, &e), 0);       /* École */
    ecole = e.id;
    CHECK_EQ(create(&v, docs, "Zebra", OOFS_KIND_FILE, 0), 0);
    CHECK_EQ(create(&v, docs, "apple", OOFS_KIND_FILE, 0), 0);
    CHECK_EQ(create(&v, docs, "\xE9" "COLE", OOFS_KIND_FILE, 0), OOFS_EEXIST);
    CHECK_EQ(create(&v, docs, "a:b", OOFS_KIND_FILE, 0), OOFS_ENAME);
    CHECK_EQ(create(&v, docs, ".", OOFS_KIND_FILE, 0), OOFS_ENAME);
    CHECK_EQ(create(&v, docs, "", OOFS_KIND_FILE, 0), OOFS_ENAME);
    CHECK_EQ(create(&v, 999, "x", OOFS_KIND_FILE, 0), OOFS_ENOENT);
    CHECK_EQ(create(&v, 0, "x", OOFS_KIND_FILE, 0), OOFS_ENOENT);
    CHECK_EQ(lookup(&v, docs, "zebra", &e), 0);
    CHECK_EQ(create(&v, e.id, "x", OOFS_KIND_FILE, 0), OOFS_ENOTDIR);
    CHECK_EQ(create(&v, docs, "x", 3, 0), OOFS_EINVAL);
    /* lookup in any case gives the name as typed */
    CHECK_EQ(lookup(&v, 1, "dOcUmEnTs", &e), 0);
    CHECK(same_name(&e, "Documents") && e.id == docs && e.parent == 1);
    CHECK_EQ(lookup(&v, docs, "\xE9" "COLE", &e), 0);
    CHECK(same_name(&e, "\xC9" "cole"));
    CHECK_EQ(lookup(&v, docs, "nothing", &e), OOFS_ENOENT);
    /* by ID, and by path */
    CHECK_EQ(oofs_get(&v, ecole, &e), 0);
    CHECK(same_name(&e, "\xC9" "cole") && e.parent == docs);
    CHECK_EQ(oofs_get(&v, 12345, &e), OOFS_ENOENT);
    CHECK_EQ(oofs_get(&v, 0, &e), OOFS_ENOENT);
    CHECK_EQ(resolve(&v, "/documents//\xC9" "COLE/", &e), 0);
    CHECK_EQ(e.id, ecole);
    CHECK_EQ(resolve(&v, "Documents/./zebra", &e), 0);
    CHECK(same_name(&e, "Zebra"));
    CHECK_EQ(resolve(&v, "Documents/\xC9" "cole/../Zebra", &e), 0);
    CHECK(same_name(&e, "Zebra"));
    CHECK_EQ(resolve(&v, "/../..", &e), 0);
    CHECK_EQ(e.id, 1);
    CHECK_EQ(resolve(&v, "Documents/Zebra/x", &e), OOFS_ENOTDIR);
    CHECK_EQ(resolve(&v, "Documents/none/x", &e), OOFS_ENOENT);
    /* readdir: dictionary order, apple, École, Zebra */
    n = 0;
    CHECK_EQ(oofs_readdir(&v, docs, 0, &e), 0);
    do {
        if (n == 0) CHECK(same_name(&e, "apple"));
        if (n == 1) CHECK(same_name(&e, "\xC9" "cole"));
        if (n == 2) CHECK(same_name(&e, "Zebra"));
        n++;
    } while (oofs_readdir(&v, docs, &e, &e) == 0);
    CHECK_EQ(n, 3);
    CHECK_EQ(oofs_readdir(&v, ecole, 0, &e), OOFS_ENOENT);
    CHECK_EQ(lookup(&v, docs, "apple", &f), 0);
    CHECK_EQ(oofs_readdir(&v, f.id, 0, &e), OOFS_ENOTDIR);
    CHECK_EQ(oofs_readdir(&v, 4444, 0, &e), OOFS_ENOENT);
    /* the counts and counters */
    CHECK_EQ(oofs_get(&v, docs, &e), 0);
    CHECK_EQ(e.entries, 3);
    CHECK_EQ(e.change, 4);
    CHECK_EQ(v.hdr.file_count, 2);
    CHECK_EQ(v.hdr.folder_count, 2);
    CHECK_EQ(v.hdr.next_id, 20);
    CHECK_EQ(v.hdr.change, 5);
    CHECK_EQ(fsck(&v), 0);

    /* rename: case only, in place */
    change = v.hdr.change;
    CHECK_EQ(rename_(&v, docs, "apple", docs, "Apple"), 0);
    CHECK_EQ(lookup(&v, docs, "APPLE", &e), 0);
    CHECK(same_name(&e, "Apple") && e.id == f.id);
    CHECK_EQ(v.hdr.change, change + 1);
    CHECK_EQ(oofs_get(&v, docs, &e), 0);
    CHECK_EQ(e.change, 5);
    CHECK_EQ(rename_(&v, docs, "apple", docs, "Apple"), 0);
    CHECK_EQ(v.hdr.change, change + 1);                    /* nothing to change */
    CHECK_EQ(rename_(&v, docs, "Apple", docs, "ZEBRA"), OOFS_EEXIST);
    /* moved to the root and renamed: its ID and thread follow */
    CHECK_EQ(rename_(&v, docs, "Apple", 1, "Pear"), 0);
    CHECK_EQ(oofs_get(&v, f.id, &e), 0);
    CHECK(same_name(&e, "Pear") && e.parent == 1);
    CHECK_EQ(lookup(&v, docs, "apple", &e), OOFS_ENOENT);
    CHECK_EQ(oofs_get(&v, docs, &e), 0);
    CHECK_EQ(e.entries, 2);
    CHECK_EQ(oofs_get(&v, 1, &e), 0);
    CHECK_EQ(e.entries, 2);
    /* a folder into itself, or below itself: refused */
    CHECK_EQ(rename_(&v, 1, "Documents", docs, "D"), OOFS_EINVAL);
    CHECK_EQ(rename_(&v, 1, "Documents", ecole, "D"), OOFS_EINVAL);
    CHECK_EQ(rename_(&v, 1, "Nope", 1, "D"), OOFS_ENOENT);
    CHECK_EQ(rename_(&v, 1, "Pear", 1, "a/b"), OOFS_ENAME);
    CHECK_EQ(rename_(&v, 1, "Pear", f.id, "x"), OOFS_ENOTDIR);
    /* a folder moved, with what is in it */
    CHECK_EQ(rename_(&v, docs, "\xC9" "cole", 1, "School"), 0);
    CHECK_EQ(create(&v, ecole, "Notes", OOFS_KIND_FILE, &g), 0);
    CHECK_EQ(resolve(&v, "School/notes", &e), 0);
    CHECK_EQ(e.id, g.id);
    CHECK_EQ(fsck(&v), 0);

    /* remove */
    CHECK_EQ(remove_(&v, 1, "School"), OOFS_ENOTEMPTY);
    CHECK_EQ(remove_(&v, ecole, "NOTES"), 0);
    CHECK_EQ(oofs_get(&v, g.id, &e), OOFS_ENOENT);
    CHECK_EQ(remove_(&v, 1, "School"), 0);
    CHECK_EQ(remove_(&v, 1, "School"), OOFS_ENOENT);
    CHECK_EQ(v.hdr.folder_count, 1);
    CHECK_EQ(v.hdr.file_count, 2);
    CHECK_EQ(fsck(&v), 0);
    /* IDs are never given twice; past 0xFFFFFFFE, none are left */
    CHECK_EQ(create(&v, 1, "New", OOFS_KIND_FILE, &e), 0);
    CHECK_EQ(e.id, 21);
    v.hdr.next_id = 0xFFFFFFFEUL;
    CHECK_EQ(create(&v, 1, "Last", OOFS_KIND_FILE, &e), 0);
    CHECK_EQ(e.id, 0xFFFFFFFEUL);
    CHECK_EQ(create(&v, 1, "Past", OOFS_KIND_FILE, &e), OOFS_ENOSPC);
    CHECK_EQ(fsck(&v), 0);
    /* read-only */
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0);
    CHECK_EQ(create(&v, 1, "x", OOFS_KIND_FILE, 0), OOFS_EROFS);
    CHECK_EQ(remove_(&v, 1, "Last"), OOFS_EROFS);
    CHECK_EQ(lookup(&v, 1, "last", &e), 0);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(lookup(&v, 1, "last", &e), OOFS_EBUSY);
    oofs_ramdev_free(&r);
}

/* ---- deep trees: the largest records at every node size, the depth growing and shrinking ---- */
static void test_deep(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry e;
    uint8_t name[255];
    uint32_t i, j, n, maxdepth, count;
    int ns, order;

    for (ns = 11; ns <= 13; ns++) {
        for (order = 0; order < 3; order++) {
            count = ns == 11 ? 400 : ns == 12 ? 600 : 1200;
            make(&r, &v, 65536, 10, (uint8_t)ns);
            maxdepth = 0;
            for (i = 0; i < count; i++) {
                if (oofs_create(&v, 1, name, mkname(name, i, 255), i % 3 ? OOFS_KIND_FILE : OOFS_KIND_FOLDER, 0))
                    break;
                if (v.cat.depth > maxdepth)
                    maxdepth = v.cat.depth;
            }
            CHECK_EQ(i, count);
            CHECK(maxdepth >= 3);
            CHECK_EQ(fsck(&v), 0);
            n = 0;
            if (oofs_readdir(&v, 1, 0, &e) == 0) {
                do
                    n++;
                while (oofs_readdir(&v, 1, &e, &e) == 0);
            }
            CHECK_EQ(n, count);
            /* removed in three orders: as made, backwards, and from the middle out */
            for (i = 0; i < count; i++) {
                j = order == 0 ? i : order == 1 ? count - 1 - i
                  : i & 1 ? count / 2 + i / 2 : count / 2 - 1 - i / 2;
                if (oofs_remove(&v, 1, name, mkname(name, j, 255)))
                    break;
                if (i == count / 2)
                    CHECK_EQ(fsck(&v), 0);
            }
            CHECK_EQ(i, count);
            CHECK_EQ(v.cat.depth, 1);
            CHECK_EQ(v.cat.records, 2);
            CHECK_EQ(v.cat.free_nodes, v.cat.nodes - 2);
            CHECK_EQ(fsck(&v), 0);
            oofs_unmount(&v);
            oofs_ramdev_free(&r);
        }
    }
}

/* ---- a tree growing: in place while it can, then into more extents, then refused ---- */
static void test_grow(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_hdr alt;
    uint8_t name[255], used;
    uint32_t i, j, k, end, taken, c0 = oofs_map0_bits(2048);
    int held;

    make(&r, &v, 32768, 10, 12);
    CHECK_EQ(v.cat.nodes, 2);
    for (i = 0; i < 40; i++)
        CHECK_EQ(oofs_create(&v, 1, name, mkname(name, i, 200), OOFS_KIND_FILE, 0), 0);
    CHECK(v.cat.nodes > 2);
    CHECK_EQ(v.hdr.catalog_extents[0].count * 1024, v.hdr.catalog_length);   /* one extent: it grew in place */
    CHECK_EQ(v.hdr.catalog_extents[1].count, 0);
    CHECK_EQ(oofs_hdr_read(&v, 32767, &alt), 0);                               /* the alternate knows */
    CHECK_EQ(alt.catalog_length, v.hdr.catalog_length);
    CHECK_EQ(fsck(&v), 0);
    /* a block taken after the catalog's end each time: each growth a new extent; past the header's 8, the
     * catalog's extents go in the extents tree under ID 2 (F3; point 26 said ENOSPC until then) */
    taken = 0;
    for (i = 40; i < 6000; i++) {
        struct oofs_stream st;
        uint32_t blk, run;
        st.id = OOFS_ID_CATALOG;
        st.fork = 0;
        st.nslots = 8;
        st.slot = v.hdr.catalog_extents;
        st.blocks = v.hdr.catalog_length >> 10;
        if (oofs_stream_map(&v, &st, st.blocks - 1, &blk, &run))
            break;
        end = blk + 1;
        if (oofs_bm_get(&v, end, &used) == 0 && !used && oofs_bm_mark(&v, end, 1) == 0)
            taken++;
        if (oofs_create(&v, 1, name, mkname(name, i, 200), OOFS_KIND_FILE, 0))
            break;
        if (v.ext.records >= 2)
            break;
    }
    CHECK(i < 6000);
    CHECK(v.hdr.catalog_extents[7].count != 0);
    CHECK_EQ(v.ext.records, 2);                         /* two overflow records: the catalog's 9th to 24th */
    {
        uint32_t covered = 0, rpos;
        struct oofs_extent x[8];
        for (k = 0; k < 8; k++)
            covered += v.hdr.catalog_extents[k].count;
        CHECK(v.hdr.catalog_length >> 10 > covered);
        CHECK_EQ(oofs_ext_floor(&v, OOFS_ID_CATALOG, 0, covered, &rpos, x), 0);
        CHECK_EQ(rpos, covered);                        /* the first starts where the header's end */
    }
    for (j = 0; j < i; j++) {                           /* every entry found again, through every extent */
        uint16_t n = mkname(name, j, 200);
        CHECK_EQ(oofs_lookup(&v, 1, name, n, 0), 0);
    }
    /* the taken blocks given back */
    for (k = 0; k < v.hdr.total_blocks - 1 && taken; k++) {
        uint32_t m, sum = 0;
        if (k < v.hdr.catalog_extents[0].start || oofs_bm_get(&v, k, &used) || !used)
            continue;
        for (held = 0, m = 0; m < (v.hdr.catalog_length >> 10); m += sum) {
            struct oofs_stream st;
            uint32_t blk, run;
            st.id = OOFS_ID_CATALOG; st.fork = 0; st.nslots = 8; st.slot = v.hdr.catalog_extents;
            st.blocks = v.hdr.catalog_length >> 10;
            if (oofs_stream_map(&v, &st, m, &blk, &run))
                break;
            if (k >= blk && k < blk + run)
                held = 1;
            sum = run;
        }
        for (j = 0; j < 8; j++)
            if (k >= v.hdr.extents_extents[j].start
                && k < v.hdr.extents_extents[j].start + v.hdr.extents_extents[j].count)
                held = 1;
        if (!held && oofs_bm_free(&v, k, 1) == 0)
            taken--;
    }
    CHECK_EQ(taken, 0);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);

    /* map nodes: a catalog of 2 KiB nodes past 15,696 nodes needs one; its bits work, and fsck walks it */
    make(&r, &v, 148096, 10, 11);
    CHECK_EQ(oofs_tree_grow(&v, &v.cat, 16000), 0);
    CHECK(v.cat.nodes > c0);
    CHECK_EQ(oofs_map_get(&v, &v.cat, c0, &used), 0);
    CHECK_EQ(used, 1);                                  /* the map node, at the first node it covers */
    CHECK_EQ(v.cat.free_nodes, v.cat.nodes - 3);
    CHECK_EQ(fsck(&v), 0);
    k = 0;
    while (k < c0 && oofs_node_alloc(&v, &v.cat, &k) == 0)
        ;
    CHECK_EQ(k, c0 + 1);                                /* the first node past the header's map */
    CHECK_EQ(oofs_map_get(&v, &v.cat, k, &used), 0);
    CHECK_EQ(used, 1);
    for (i = 2; i <= k; i++)
        if (i != c0)
            oofs_node_free(&v, &v.cat, i);
    CHECK_EQ(v.cat.free_nodes, v.cat.nodes - 3);
    CHECK_EQ(oofs_tree_flush(&v, &v.cat), 0);
    CHECK_EQ(fsck(&v), 0);
    for (i = 0; i < 50; i++)
        CHECK_EQ(oofs_create(&v, 1, name, mkname(name, i, 100), OOFS_KIND_FOLDER, 0), 0);
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

/* ---- fsck against a damaged catalog ---- */

/* The raw bytes of the record with key (parent, name), or of id's thread when name is 0. */
static uint8_t *raw_rec(struct oofs *v, struct oofs_ramdev *r, uint32_t parent, const char *name)
{
    uint8_t *rr;
    uint16_t len;
    uint32_t lba, run;

    if (name) {
        oofs_cat_key(v->key, parent, (const uint8_t *)name, (uint8_t)strlen(name), 0);
    } else {
        oofs_put32le(v->key, parent);
        v->key[4] = v->key[5] = 0;
    }
    if (oofs_bt_search(v, &v->cat, v->key, v->node, &rr, &len)
        || oofs_node_lba(v, &v->cat, v->path[0].node, 0, &lba, &run))
        abort();
    return r->data + (size_t)lba * 512 + (size_t)(rr - v->node);
}

/* The raw bytes of a catalog node's first sector. */
static uint8_t *raw_node(struct oofs *v, struct oofs_ramdev *r, uint32_t k)
{
    uint32_t lba, run;

    if (oofs_node_lba(v, &v->cat, k, 0, &lba, &run))
        abort();
    return r->data + (size_t)lba * 512;
}

static uint32_t check_errors(struct oofs *v, uint8_t flags, uint32_t *fixed)
{
    struct oofs_check_result res;

    if (oofs_check(v, flags, report, 0, &res))
        return 9999;
    if (fixed)
        *fixed = res.fixed;
    return res.errors;
}

static void test_fsck(void)
{
    struct oofs_ramdev r;
    struct oofs v;
    struct oofs_entry a, b, c;
    uint32_t fixed;

    /* Each: a small catalog, one thing damaged on the device under the unmounted volume, and fsck finding it. */
#define DAMAGE(stmt) do { \
        make(&r, &v, 8192, 10, 12); \
        create(&v, 1, "Alpha", OOFS_KIND_FOLDER, &a); \
        create(&v, a.id, "Beta", OOFS_KIND_FILE, &b); \
        create(&v, 1, "Gamma", OOFS_KIND_FILE, &c); \
        oofs_unmount(&v); \
        CHECK_EQ(oofs_mount(&v, OOFS_MOUNT_RDONLY), 0); \
        stmt; \
        oofs_unmount(&v); \
        CHECK(check_errors(&v, 0, 0) >= 1); \
        oofs_ramdev_free(&r); } while (0)
    DAMAGE(raw_rec(&v, &r, 1, "Alpha")[10 + 72] = 2);          /* a folder's entries */
    DAMAGE(raw_rec(&v, &r, b.id, 0)[6 + 4] = 1);               /* a thread's parent */
    DAMAGE(raw_rec(&v, &r, b.id, 0)[6 + 9] ^= 1);              /* a thread's name */
    DAMAGE(raw_rec(&v, &r, c.id, 0)[6 + 2] = OOFS_KIND_FOLDER);/* a thread's kind */
    DAMAGE(raw_rec(&v, &r, 1, "Gamma")[10 + 4] = 99);          /* a record's ID */
    DAMAGE(raw_rec(&v, &r, 1, "Gamma")[10 + 0] = 5);           /* its kind */
    DAMAGE(raw_rec(&v, &r, 1, "Gamma")[10 + 3] = 0x80);        /* a reserved flag */
    DAMAGE(raw_rec(&v, &r, 1, "Gamma")[10 + 21] = 0xFF);       /* a date that isn't one */
    DAMAGE(raw_rec(&v, &r, 1, "Gamma")[10 + 72] = 1);          /* a length without blocks */
    DAMAGE(raw_rec(&v, &r, 1, "Gamma")[10 + 100] = 0x80);      /* a case bit past the name */
    DAMAGE(raw_rec(&v, &r, 1, "Gamma")[5] = 0x49);             /* a key out of order */
    DAMAGE(raw_node(&v, &r, 0)[16 + 12] = 9);                  /* the header record's records */
    DAMAGE(raw_node(&v, &r, 0)[16 + 20] = 9);                  /* its free_nodes */
    DAMAGE(raw_node(&v, &r, 0)[16 + 28] = 2);                  /* its depth */
    DAMAGE(raw_node(&v, &r, 0)[80] = 1);                       /* the root leaf free in the map */
    DAMAGE(raw_node(&v, &r, 1)[4] = 3);                        /* a leaf's prev */
#undef DAMAGE

    /* the counts and next_id: errors; -y sets them from the catalog */
    make(&r, &v, 8192, 10, 12);
    create(&v, 1, "Alpha", OOFS_KIND_FOLDER, &a);
    create(&v, 1, "Gamma", OOFS_KIND_FILE, &c);
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(check_errors(&v, 0, 0), 0);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    v.hdr.next_id = c.id;
    v.hdr.file_count = 7;
    v.hdr.folder_count = 0;
    CHECK_EQ(oofs_unmount(&v), 0);
    CHECK_EQ(check_errors(&v, 0, 0), 3);
    CHECK_EQ(check_errors(&v, OOFS_CHK_REPAIR, &fixed), 0);
    CHECK_EQ(fixed, 3);
    CHECK_EQ(check_errors(&v, 0, 0), 0);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(v.hdr.next_id, c.id + 1);
    CHECK_EQ(v.hdr.file_count, 1);
    CHECK_EQ(v.hdr.folder_count, 1);

    /* point 23: after a crash the primary is lost and the alternate's next_id lags; -y restores the primary
     * with next_id past every ID in the catalog */
    create(&v, 1, "Delta", OOFS_KIND_FILE, &b);
    create(&v, 1, "Epsilon", OOFS_KIND_FILE, &b);
    CHECK_EQ(oofs_sync(&v), 0);                         /* the primary has them; the alternate doesn't */
    v.mounted = 0;
    r.data[OOFS_HDR_SECTOR * 512 + 0x30] ^= 0xFF;       /* the primary's CRC fails */
    CHECK(check_errors(&v, 0, 0) >= 1);
    CHECK_EQ(check_errors(&v, OOFS_CHK_REPAIR, &fixed), 0);
    CHECK(fixed >= 1);
    CHECK_EQ(oofs_mount(&v, 0), 0);
    CHECK_EQ(v.hdr.next_id, b.id + 1);
    CHECK_EQ(v.hdr.file_count, 3);
    CHECK_EQ(create(&v, 1, "Zeta", OOFS_KIND_FILE, &a), 0);
    CHECK_EQ(a.id, b.id + 1);                           /* no ID given twice */
    CHECK_EQ(fsck(&v), 0);
    oofs_unmount(&v);
    oofs_ramdev_free(&r);
}

int main(void)
{
    test_nodes();
    test_btree_edges();
    test_catalog();
    test_deep();
    test_grow();
    test_fsck();
    printf("btree: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
