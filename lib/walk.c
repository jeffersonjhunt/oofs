/* walk.c: fsck's walk of a B-tree, and of the catalog's records (spec/format.md, "B-tree nodes", "The catalog").
 *
 * The map: the header node's map record and each map node in the next chain, as many as the tree's nodes need, no
 * bit set past them, free_nodes their count of 0s. The tree, a height at a time from the root down, each height's
 * chain followed from its leftmost node: every node's layout and records (oofs_bt_read), its map bit, its prev
 * link, the keys rising strictly along the chain; each index record's child read, its height one less, its first
 * key at or above the index key (equal at the leftmost nodes), and the children's links in the index records'
 * order, the last ending its chain; every leaf record found again by a search from the root; the header record's
 * root, first_leaf, last_leaf, records and depth. With the prev links checked, no node is reached twice, so the
 * nodes reached, the header node and the map nodes are exactly the map's 1s.
 *
 * The catalog's records, at the leaves: each record's form (kind, length, ID, name and case map, flags, dates,
 * reserved bytes), its streams (own.c), its thread (and each thread's record), every parent a folder, and each
 * folder's entries (with repair asked, a wrong one is noted and mended after the walk, in check.c). Two
 * node buffers: v->node holds the node walked, v->node2 a child or a search's leaf. v->rec keeps the last key seen;
 * v->crec a name decoded. */
#include <string.h>
#include "oofs_int.h"
#include "oofs_order.h"

struct walk {
    struct oofs_chk *c;
    struct oofs_tree *t;
    uint32_t reached, records, map_used, map_nodes;
    uint32_t run_parent, run_count, entries_sum, entries_records;
    uint8_t  in_run, run_bad, saw_root, map_ok, stop;
};

#define CAT(w) ((w)->t->tree == OOFS_TREE_CATALOG)
#define PICK(w, a, b) (CAT(w) ? (a) : (b))

static void err(struct walk *w, const char *fmt, uint32_t a, uint32_t b)
{
    oofs_chk_error(w->c, fmt, a, b);
}

/* ---- The map ---- */

static OOFS_NOINLINE void check_map(struct walk *w)
{
    struct oofs *v = w->c->v;
    struct oofs_tree *t = w->t;
    uint16_t N = OOFS_NSIZE(v);
    uint32_t c0 = oofs_map0_bits(N), cn = oofs_mapn_bits(N), need, region = 0, off = OOFS_MAP0_OFF, base = 0;
    uint32_t cap = c0, i, k, lba, run, nx, past = 0;
    uint8_t x, bit, *n = v->node;
    int e;

    need = t->nodes > c0 ? (t->nodes - c0 + cn - 1) / cn : 0;
    for (;;) {
        for (i = 0; i < cap / 8; i++) {
            if (i == 0 || ((off + i) & (OOFS_SECTOR - 1)) == 0) {
                e = oofs_node_lba(v, t, region, (off + i) >> OOFS_SECTOR_SHIFT, &lba, &run);
                if (!e)
                    e = oofs_read_sectors(v, lba, 1, v->sec);
                if (e) {
                    err(w, PICK(w, "the catalog's map can't be read at node %lu",
                                "the extents tree's map can't be read at node %lu"), region, 0);
                    return;
                }
            }
            x = v->sec[(off + i) & (OOFS_SECTOR - 1)];
            for (bit = 0; bit < 8; bit++) {
                k = base + i * 8 + bit;
                if (!((x >> bit) & 1))
                    continue;
                if (k < t->nodes)
                    w->map_used++;
                else
                    past++;
            }
        }
        e = oofs_node_lba(v, t, region, 0, &lba, &run);
        if (!e)
            e = oofs_read_sectors(v, lba, 1, v->sec);
        if (e)
            return;
        nx = oofs_get32le(v->sec);
        if (w->map_nodes == need) {
            if (nx)
                err(w, PICK(w, "the catalog's map chain goes past the %lu map nodes it needs",
                            "the extents tree's map chain goes past the %lu map nodes it needs"), need, 0);
            break;
        }
        if (nx == 0 || nx >= t->nodes) {
            err(w, PICK(w, "the catalog's map chain ends after %lu map nodes; it needs %lu",
                        "the extents tree's map chain ends after %lu map nodes; it needs %lu"), w->map_nodes, need);
            return;
        }
        e = oofs_node_read(v, t, nx, n);
        if (e || n[8] != OOFS_NK_MAP || n[9] != 0 || oofs_nd_count(n) != 1 || oofs_get32le(n + 4) != 0
            || oofs_get32le(n + 12) != 0 || oofs_nd_off(n, N, 0) != OOFS_ND_DESC || oofs_nd_off(n, N, 1) != N - 4) {
            err(w, PICK(w, "the catalog's map node %lu is malformed", "the extents tree's map node %lu is malformed"),
                nx, 0);
            return;
        }
        if (oofs_map_get(v, t, nx, &bit) || !bit)
            err(w, PICK(w, "the catalog's map node %lu is free in its own map",
                        "the extents tree's map node %lu is free in its own map"), nx, 0);
        w->map_nodes++;
        region = nx;
        base += cap;
        off = OOFS_ND_DESC;
        cap = cn;
    }
    if (past)
        err(w, PICK(w, "the catalog's map has %lu bits set past its nodes",
                    "the extents tree's map has %lu bits set past its nodes"), past, 0);
    if (oofs_map_get(v, t, 0, &bit) || !bit)
        err(w, PICK(w, "the catalog's map doesn't hold its header node",
                    "the extents tree's map doesn't hold its header node"), 0, 0);
    w->map_ok = 1;
}

/* ---- The catalog's records ---- */

static uint16_t key_size(uint8_t n)
{
    return (uint16_t)((5u + n + 1u) & ~1u);
}

/* Search the catalog for the key in v->key; the record in v->node2. */
static int find(struct walk *w, uint8_t **r, uint16_t *len)
{
    return oofs_bt_search(w->c->v, w->t, w->c->v->key, w->c->v->node2, r, len);
}

/* A run of records under one parent ends: the parent must be a folder whose entries count them. */
static void close_run(struct walk *w)
{
    struct oofs *v = w->c->v;
    uint8_t *r, *d, n;
    uint16_t len;

    if (!w->in_run)
        return;
    w->in_run = 0;
    oofs_put32le(v->key, w->run_parent);
    v->key[4] = v->key[5] = 0;
    if (find(w, &r, &len) || len < 16 || oofs_get16le(r + 6) != OOFS_KIND_THREAD
        || oofs_get16le(r + 8) != OOFS_KIND_FOLDER) {
        err(w, "%lu records have parent %lu, which isn't a folder", w->run_count, w->run_parent);
        w->run_bad = 1;
        return;
    }
    d = r + 6;
    n = d[8];
    if (len < 6 + 9 + n) {
        w->run_bad = 1;
        return;                         /* the thread's own check reports it */
    }
    oofs_put32le(v->key, oofs_get32le(d + 4));
    v->key[4] = n;
    memcpy(v->key + 5, d + 9, n);
    if (!(n & 1))
        v->key[5 + n] = 0;
    if (find(w, &r, &len) || len < key_size(n) + 80) {
        w->run_bad = 1;
        return;                         /* reported as the thread's */
    }
    d = r + key_size(n);
    if (oofs_get32le(d + 72) != w->run_count) {
        if (w->c->repair) {
            w->c->entries_bad++;        /* mended after the walk, if the volume is otherwise sound */
            oofs_chk_info(w->c, "folder %lu's entries field is wrong: it holds %lu records", w->run_parent,
                          w->run_count);
        } else {
            err(w, "folder %lu's entries field is wrong: it holds %lu records", w->run_parent, w->run_count);
        }
        w->run_bad = 1;
    }
}

static void check_thread(struct walk *w, const uint8_t *r, uint16_t len)
{
    struct oofs *v = w->c->v;
    uint32_t id = oofs_get32le(r), parent;
    const uint8_t *d = r + 6;
    uint8_t *f, n;
    uint16_t target, flen, i;

    if (r[4] != 0 || len < 16) {
        err(w, "the thread for %lu is malformed", id, 0);
        return;
    }
    target = oofs_get16le(d + 2);
    parent = oofs_get32le(d + 4);
    n = d[8];
    if (len != 6 + ((9u + n + 1u) & ~1u) || (!(n & 1) && d[9 + n] != 0)
        || (target != OOFS_KIND_FOLDER && target != OOFS_KIND_FILE)) {
        err(w, "the thread for %lu is malformed", id, 0);
        return;
    }
    for (i = 0; i < n; i++)
        if (d[9 + i] >= OOFS_PLACE_CAPITAL_FIRST) {
            err(w, "the thread for %lu holds a place no key may hold", id, 0);
            return;
        }
    if (id == OOFS_ID_ROOT ? parent != 0 || n != 0 || target != OOFS_KIND_FOLDER
                           : id < OOFS_FIRST_ID || parent == 0 || n == 0) {
        err(w, "the thread for %lu names parent %lu, which can't be", id, parent);
        return;
    }
    oofs_put32le(v->key, parent);
    v->key[4] = n;
    memcpy(v->key + 5, d + 9, n);
    if (!(n & 1))
        v->key[5 + n] = 0;
    if (find(w, &f, &flen)) {
        err(w, "the thread for %lu leads to no record (parent %lu)", id, parent);
        return;
    }
    if (flen < key_size(n) + 8 || oofs_get16le(f + key_size(n)) != target
        || oofs_get32le(f + key_size(n) + 4) != id)
        err(w, "the thread for %lu leads to another record (parent %lu)", id, parent);
}

/* A record's thread: present, of its kind, naming its key. */
static void check_own_thread(struct walk *w, const uint8_t *r, uint32_t id, uint16_t kind)
{
    struct oofs *v = w->c->v;
    uint8_t *f, n = r[4];
    uint16_t flen;

    oofs_put32le(v->key, id);
    v->key[4] = v->key[5] = 0;
    if (find(w, &f, &flen) || flen < 16 || oofs_get16le(f + 6) != OOFS_KIND_THREAD
        || oofs_get16le(f + 8) != kind || oofs_get32le(f + 10) != oofs_get32le(r) || f[14] != n
        || flen < 15 + n || memcmp(f + 15, r + 5, n) != 0)
        err(w, "the record for %lu has no thread that names it (parent %lu)", id, oofs_get32le(r));
}

/* A record's streams (own.c): the attribute stream, and a file's data. */
static OOFS_NOINLINE void check_streams(struct walk *w, const uint8_t *d, uint32_t id, uint16_t kind)
{
    struct oofs_extent e[3];
    int i;

    e[0].start = oofs_get32le(d + 32);
    e[0].count = oofs_get32le(d + 36);
    oofs_chk_stream(w->c, id, OOFS_FORK_ATTR, e, 1, oofs_get32le(d + 28));
    if (kind != OOFS_KIND_FILE)
        return;
    for (i = 0; i < 3; i++) {
        e[i].start = oofs_get32le(d + 76 + 8 * i);
        e[i].count = oofs_get32le(d + 80 + 8 * i);
    }
    oofs_chk_stream(w->c, id, OOFS_FORK_DATA, e, 3, oofs_get32le(d + 72));
}

static void check_entry(struct walk *w, const uint8_t *r, uint16_t len, uint16_t kind)
{
    struct oofs *v = w->c->v;
    uint8_t n = r[4], *name = v->crec, f, bit;
    uint16_t K = key_size(n), C = oofs_case_size(n), i, flags;
    uint32_t parent = oofs_get32le(r), id, date;
    const uint8_t *d = r + K, *cm = d + 100;
    int root = parent == 0;

    if (len < K + 8) {
        err(w, "a record under parent %lu is too short", parent, 0);
        return;
    }
    id = oofs_get32le(d + 4);
    if (root ? n != 0 || kind != OOFS_KIND_FOLDER || id != OOFS_ID_ROOT : n == 0 || id < OOFS_FIRST_ID) {
        err(w, "the record for %lu under parent %lu can't be (its ID, name or kind)", id, parent);
        return;
    }
    if (len != K + 100 + C) {
        err(w, "the record for %lu is %lu bytes long, not its size", id, len);
        return;
    }
    if (root)
        w->saw_root = 1;
    if (id > w->c->max_id)
        w->c->max_id = id;

    /* the name, from its key and case map */
    for (i = 0; i < n; i++) {
        if (r[5 + i] >= OOFS_PLACE_CAPITAL_FIRST) {
            err(w, "the record for %lu has a place no key may hold", id, 0);
            return;
        }
        f = oofs_unorder[r[5 + i]];
        bit = (uint8_t)((cm[i / 8] >> (i % 8)) & 1);
        if (bit && oofs_upper[f] == f)
            err(w, "the record for %lu has a case bit for a character with no capital", id, 0);
        name[i] = bit ? oofs_upper[f] : f;
    }
    for (i = n; i < 8u * C; i++)
        if ((cm[i / 8] >> (i % 8)) & 1) {
            err(w, "the record for %lu has case bits past its name", id, 0);
            break;
        }
    if ((!(n & 1) && r[5 + n] != 0) || (n && oofs_name_check(name, n, OOFS_NAME_MAX)))
        err(w, "the record for %lu has a name the rules refuse", id, 0);

    /* the fields */
    flags = oofs_get16le(d + 2);
    if ((flags & 0xFFC0u) || (kind == OOFS_KIND_FILE && (flags & 0x0008u))) {
        if (w->c->repair)
            w->c->flags_bad++;          /* cleared after the walk (attr.c), if the volume is otherwise sound */
        else
            err(w, "the record for %lu has flags %lu that can't be", id, flags);
    }
    for (i = 16; i <= 24; i += 4) {
        date = oofs_get32le(d + i);
        if (date && !oofs_date_valid(date))
            err(w, "the record for %lu has a date that isn't one (%lu)", id, date);
    }
    check_streams(w, d, id, kind);
    if (kind == OOFS_KIND_FOLDER) {
        for (i = 80; i < 100; i++)
            if (d[i]) {
                err(w, "the folder record for %lu has reserved bytes set", id, 0);
                break;
            }
        w->entries_sum += oofs_get32le(d + 72);
    }
    if (!root) {
        if (kind == OOFS_KIND_FILE)
            w->c->files++;
        else
            w->c->folders++;
        if (!w->in_run || parent != w->run_parent) {
            close_run(w);
            w->in_run = 1;
            w->run_parent = parent;
            w->run_count = 0;
        }
        w->run_count++;
        w->entries_records++;
    }
    check_own_thread(w, r, id, kind);
}

static void check_cat_record(struct walk *w, const uint8_t *r, uint16_t len)
{
    uint16_t K = key_size(r[4]), kind;

    kind = oofs_get16le(r + K);         /* oofs_bt_read made sure the record holds it */
    if (kind == OOFS_KIND_THREAD)
        check_thread(w, r, len);
    else if (kind == OOFS_KIND_FOLDER || kind == OOFS_KIND_FILE)
        check_entry(w, r, len, kind);
    else
        err(w, "a catalog record under %lu is of kind %lu", oofs_get32le(r), kind);
}

/* ---- The tree ---- */

static int read_node(struct walk *w, uint32_t k, uint8_t *b, uint16_t h)
{
    int e = oofs_bt_read(w->c->v, w->t, k, b, h);

    if (e == OOFS_EIO)
        err(w, PICK(w, "the catalog's node %lu can't be read", "the extents tree's node %lu can't be read"), k, 0);
    else if (e)
        err(w, PICK(w, "the catalog's node %lu, at height %lu, is malformed",
                    "the extents tree's node %lu, at height %lu, is malformed"), k, h);
    return e;
}

/* An index record's child, in v->node2, against the record and the child before it. */
static OOFS_NOINLINE int check_child(struct walk *w, const uint8_t *r, uint16_t h, uint32_t *last, uint32_t *last_next, int leftmost)
{
    struct oofs *v = w->c->v;
    uint16_t N = OOFS_NSIZE(v);
    uint32_t child = oofs_get32le(r + oofs_key_size(w->t, r));
    uint8_t *b = v->node2;
    int c;

    if (read_node(w, child, b, (uint16_t)(h - 1)))
        return 1;
    if (oofs_get32le(b + 4) != *last || (*last && *last_next != child))
        err(w, PICK(w, "the catalog's node %lu isn't linked to the node before it (%lu)",
                    "the extents tree's node %lu isn't linked to the node before it (%lu)"), child, *last);
    c = oofs_key_cmp(w->t, r, oofs_nd_rec(b, N, 0));
    if (c > 0 || (leftmost && c != 0))
        err(w, PICK(w, "the catalog's index key for node %lu isn't its least key",
                    "the extents tree's index key for node %lu isn't its least key"), child, 0);
    *last = child;
    *last_next = oofs_get32le(b);
    return 0;
}

static OOFS_NOINLINE void check_leaf_record(struct walk *w, uint32_t k, uint16_t i, uint8_t *r, uint16_t len)
{
    struct oofs *v = w->c->v;
    uint8_t *f;
    uint16_t flen;

    w->records++;
    if (oofs_bt_search(v, w->t, r, v->node2, &f, &flen) || v->path[0].node != k || v->path[0].idx != i
        || v->below)
        err(w, PICK(w, "the catalog's record %lu in node %lu isn't found by a search from the root",
                    "the extents tree's record %lu in node %lu isn't found by a search from the root"), i, k);
    if (CAT(w))
        check_cat_record(w, r, len);
}

/* One height: the chain from leftmost. *next_left gets the leftmost child. */
static OOFS_NOINLINE void walk_height(struct walk *w, uint16_t h, uint32_t leftmost, uint32_t *next_left)
{
    struct oofs *v = w->c->v;
    struct oofs_tree *t = w->t;
    uint16_t N = OOFS_NSIZE(v), n, i;
    uint32_t k = leftmost, prev = 0, steps = 0, last = 0, last_next = 0;
    uint8_t *a = v->node, *r, bit, have_key = 0;

    while (k) {
        if (++steps > t->nodes) {
            err(w, PICK(w, "the catalog's chain at height %lu loops", "the extents tree's chain at height %lu loops"),
                h, 0);
            w->stop = 1;
            return;
        }
        if (read_node(w, k, a, h)) {
            w->stop = 1;
            return;
        }
        if (oofs_get32le(a + 4) != prev)
            err(w, PICK(w, "the catalog's node %lu has prev %lu", "the extents tree's node %lu has prev %lu"), k,
                oofs_get32le(a + 4));
        if (w->map_ok && (oofs_map_get(v, t, k, &bit) || !bit))
            err(w, PICK(w, "the catalog's node %lu is in the tree but free in its map",
                        "the extents tree's node %lu is in the tree but free in its map"), k, 0);
        w->reached++;
        n = oofs_nd_count(a);
        for (i = 0; i < n; i++) {
            r = oofs_nd_rec(a, N, i);
            if (have_key && oofs_key_cmp(t, v->rec, r) >= 0)
                err(w, PICK(w, "the catalog's keys are out of order at record %lu of node %lu",
                            "the extents tree's keys are out of order at record %lu of node %lu"), i, k);
            memcpy(v->rec, r, oofs_key_size(t, r));
            have_key = 1;
            if (h > 1) {
                if (check_child(w, r, h, &last, &last_next, k == leftmost && i == 0)) {
                    w->stop = 1;
                    return;
                }
                if (k == leftmost && i == 0)
                    *next_left = last;
            } else {
                check_leaf_record(w, k, i, r, oofs_nd_len(a, N, i));
            }
        }
        prev = k;
        k = oofs_get32le(a);
        if (h == t->depth && k) {
            err(w, PICK(w, "the catalog's root has a next node", "the extents tree's root has a next node"), 0, 0);
            break;
        }
    }
    if (h > 1 && last_next)
        err(w, PICK(w, "the catalog's last node at height %lu has a next", "the extents tree's last node at height %lu has a next"),
            h - 1, 0);
    if (h == 1 && (leftmost != t->first_leaf || prev != t->last_leaf))
        err(w, PICK(w, "the catalog's first_leaf or last_leaf is wrong (the chain runs %lu to %lu)",
                    "the extents tree's first_leaf or last_leaf is wrong (the chain runs %lu to %lu)"), leftmost, prev);
}

int oofs_walk_tree(struct oofs_chk *c, struct oofs_tree *t)
{
    struct walk w;
    uint32_t left, next_left;
    uint16_t h;

    memset(&w, 0, sizeof w);
    w.c = c;
    w.t = t;
    check_map(&w);
    if (t->root) {
        left = t->root;
        for (h = t->depth; h >= 1 && !w.stop; h--) {
            next_left = 0;
            walk_height(&w, h, left, &next_left);
            left = next_left;
        }
    }
    if (w.stop)
        return OOFS_OK;
    if (w.records != t->records)
        err(&w, PICK(&w, "the catalog's records field is %lu; its leaves hold %lu",
                     "the extents tree's records field is %lu; its leaves hold %lu"), t->records, w.records);
    if (w.map_ok && w.map_used != 1 + w.map_nodes + w.reached)
        err(&w, PICK(&w, "the catalog's map has %lu nodes in use; the tree holds %lu",
                     "the extents tree's map has %lu nodes in use; the tree holds %lu"), w.map_used,
            1 + w.map_nodes + w.reached);
    if (w.map_ok && t->free_nodes != t->nodes - w.map_used)
        err(&w, PICK(&w, "the catalog's free_nodes is %lu; its map has %lu free",
                     "the extents tree's free_nodes is %lu; its map has %lu free"), t->free_nodes,
            t->nodes - w.map_used);
    if (CAT(&w)) {
        close_run(&w);
        if (!w.saw_root)
            err(&w, "the catalog has no root folder record", 0, 0);
        if (!w.run_bad && w.entries_sum != w.entries_records) {
            if (c->repair) {
                c->entries_bad++;
                oofs_chk_info(c, "the folders' entries add to %lu; the catalog holds %lu entries", w.entries_sum,
                              w.entries_records);
            } else {
                err(&w, "the folders' entries add to %lu; the catalog holds %lu entries", w.entries_sum,
                    w.entries_records);
            }
        }
        c->cat_walked = 1;
    }
    return OOFS_OK;
}
