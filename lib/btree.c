/* btree.c: the B+-trees (spec/format.md, "B-tree nodes"): search, insert with split, delete with merge or borrow,
 * and replace, for both trees, without recursion. A walk keeps its path in v->path, one entry a height (index 0
 * the leaves); a change climbs that path bottom up, each height passing at most one change to its parent, so the
 * work is bounded by the depth, at most OOFS_MAX_DEPTH.
 *
 * Two node buffers: v->node holds the node being changed, v->node2 its new sibling (a split) or its neighbour (a
 * merge or a borrow). Links to a third node and the header record go through the sector buffer.
 *
 * The balance rule (format.md, point 27): a node other than the root keeps at least (N - 18 - R) / 2 bytes of
 * records and offsets, R the tree's largest record with its offset at that height; one that falls below merges
 * with a neighbour under the same parent if both fit in one node, and else the two share their records evenly. A
 * split shares them evenly by bytes. So a non-root index node of the catalog holds at least 4 records at 2 KiB
 * nodes, and a tree of 2^21 nodes is under 16 deep. */
#include <string.h>
#include "oofs_int.h"

enum { STOP = 0, CLIMB = 1 };

uint16_t oofs_key_size(const struct oofs_tree *t, const uint8_t *key)
{
    if (t->tree == OOFS_TREE_CATALOG)
        return (uint16_t)((5u + key[4] + 1u) & ~1u);
    return 10;
}

static int cmp32(uint32_t a, uint32_t b)
{
    return a < b ? -1 : a > b;
}

int oofs_key_cmp(const struct oofs_tree *t, const uint8_t *a, const uint8_t *b)
{
    int c = cmp32(oofs_get32le(a), oofs_get32le(b));
    uint8_t na, nb;

    if (c)
        return c;
    if (t->tree == OOFS_TREE_CATALOG) {
        na = a[4];
        nb = b[4];
        c = memcmp(a + 5, b + 5, na < nb ? na : nb);
        if (c)
            return c < 0 ? -1 : 1;
        return na < nb ? -1 : na > nb;
    }
    if (a[4] != b[4])
        return a[4] < b[4] ? -1 : 1;
    return cmp32(oofs_get32le(a + 6), oofs_get32le(b + 6));
}

/* The largest record at a height, with its offset. */
static uint16_t rec_max(const struct oofs_tree *t, uint16_t h)
{
    if (t->tree == OOFS_TREE_CATALOG)
        return h == 1 ? OOFS_REC_MAX + 2 : OOFS_KEY_MAX + 4 + 2;
    return h == 1 ? 74 + 2 : 14 + 2;
}

static uint16_t capacity(uint16_t N)
{
    return (uint16_t)(N - OOFS_ND_DESC - 2);
}

static uint16_t minimum(const struct oofs_tree *t, uint16_t N, uint16_t h)
{
    return (uint16_t)((capacity(N) - rec_max(t, h)) / 2);
}

static uint32_t child_of(const struct oofs_tree *t, const uint8_t *rec)
{
    return oofs_get32le(rec + oofs_key_size(t, rec));
}

int oofs_bt_read(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *b, uint16_t h)
{
    uint16_t N = OOFS_NSIZE(v), n, i, len, K, o, next, lim, at;
    const uint8_t *r;
    uint8_t cat = t->tree == OOFS_TREE_CATALOG;
    int err;

    if (k == 0 || k >= t->nodes)
        return OOFS_ECORRUPT;
    err = oofs_node_read(v, t, k, b);
    if (err)
        return err;
    n = oofs_nd_count(b);
    if (n == 0 || b[9] != h || b[8] != (h == 1 ? OOFS_NK_LEAF : OOFS_NK_INDEX) || oofs_get32le(b + 12) != 0
        || (uint32_t)2 * (n + 1) > (uint32_t)N - OOFS_ND_DESC)
        return OOFS_ECORRUPT;
    /* oofs_nd_valid's rules of the offsets, and each record's key, in one pass: this is most of a search's time on the
     * 65C816, so oofs_nd_off, oofs_nd_len and oofs_key_size are written out. A record is looked at once its end is
     * known to be inside the node. */
    at = (uint16_t)(N - 2);             /* where record i's offset is */
    lim = (uint16_t)(N - 2 * (n + 1));
    o = oofs_get16le(b + at);
    if (o != OOFS_ND_DESC)
        return OOFS_ECORRUPT;
    for (i = n; i; i--) {
        at = (uint16_t)(at - 2);
        next = oofs_get16le(b + at);
        if (next <= o || (next & 1) || next > lim)
            return OOFS_ECORRUPT;
        r = b + o;
        len = (uint16_t)(next - o);
        o = next;
        if (len < 6)
            return OOFS_ECORRUPT;
        K = cat ? (uint16_t)((5u + r[4] + 1u) & ~1u) : 10;
        if (h > 1) {
            if (len != K + 4 || oofs_get32le(r + K) == 0 || oofs_get32le(r + K) >= t->nodes)
                return OOFS_ECORRUPT;
        } else if (cat ? len < K + 2 : len != 74) {
            return OOFS_ECORRUPT;
        }
    }
    return OOFS_OK;
}

/* Node k of height h for a descent, into b: read and checked, but if it is there already. A buffer's node is
 * remembered (v->held, v->held2) only for the catalog, between transactions. */
static int bt_hold(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *b, uint16_t h)
{
    uint32_t *held = b == v->node ? &v->held : &v->held2;
    int err;

    if (k && *held == k && b[9] == h)
        return OOFS_OK;
    err = oofs_bt_read(v, t, k, b, h);
    if (!err)
        *held = k;
    return err;
}

/* Descend from the root to the leaf where key belongs, filling v->path and leaving the leaf in b. 1 if the leaf
 * holds key (at v->path[0].idx), 0 if not (idx is where it would go), or an error. Between transactions, a descent of
 * the catalog into v->node passes its index nodes through v->node2, so that both buffers' nodes may serve the next
 * (bt_hold). v->below notes a key under an
 * index node's first, which a sound tree never meets but at its leftmost nodes. */
static int descend(struct oofs *v, struct oofs_tree *t, const uint8_t *key, uint8_t *leaf)
{
    uint16_t N = OOFS_NSIZE(v), h, lo, hi, mid, n, i;
    uint32_t k = t->root;
    struct oofs_path *p;
    uint8_t *b, hold = t == &v->cat && leaf == v->node && OOFS_REMEMBER(v);
    int c, err;

    v->below = 0;
    if (!k || t->depth == 0 || t->depth > OOFS_MAX_DEPTH)
        return k ? OOFS_ECORRUPT : 0;
    v->path[t->depth - 1].left = v->path[t->depth - 1].right = 0;
    for (h = t->depth; h >= 1; h--) {
        b = hold && h > 1 ? v->node2 : leaf;
        err = hold ? bt_hold(v, t, k, b, h) : oofs_bt_read(v, t, k, b, h);
        if (err)
            return err;
        n = oofs_nd_count(b);
        lo = 0;
        hi = n;
        while (lo < hi) {
            mid = (uint16_t)((lo + hi) / 2);
            c = oofs_key_cmp(t, oofs_nd_rec(b, N, mid), key);
            if (h == 1 ? c < 0 : c <= 0)
                lo = (uint16_t)(mid + 1);
            else
                hi = mid;
        }
        p = &v->path[h - 1];
        p->node = k;
        if (h == 1) {
            p->idx = lo;
            return lo < n && oofs_key_cmp(t, oofs_nd_rec(b, N, lo), key) == 0;
        }
        if (lo == 0)
            v->below = 1;
        i = lo ? (uint16_t)(lo - 1) : 0;
        p->idx = i;
        p[-1].left = i ? child_of(t, oofs_nd_rec(b, N, (uint16_t)(i - 1))) : 0;
        p[-1].right = i + 1 < n ? child_of(t, oofs_nd_rec(b, N, (uint16_t)(i + 1))) : 0;
        k = child_of(t, oofs_nd_rec(b, N, i));
    }
    return OOFS_ECORRUPT;
}

int oofs_bt_search(struct oofs *v, struct oofs_tree *t, const uint8_t *key, uint8_t *b, uint8_t **rec,
                   uint16_t *len)
{
    uint16_t N = OOFS_NSIZE(v);
    int r = descend(v, t, key, b);

    if (r < 0)
        return r;
    if (r == 0)
        return OOFS_ENOENT;
    *rec = oofs_nd_rec(b, N, v->path[0].idx);
    *len = oofs_nd_len(b, N, v->path[0].idx);
    return OOFS_OK;
}

int oofs_bt_next(struct oofs *v, struct oofs_tree *t, const uint8_t *key, uint8_t *b, uint8_t **rec,
                 uint16_t *len)
{
    uint16_t N = OOFS_NSIZE(v), i;
    uint32_t next;
    int r = descend(v, t, key, b), err;

    if (r < 0)
        return r;
    if (!t->root)
        return OOFS_ENOENT;
    i = (uint16_t)(v->path[0].idx + r);
    if (i >= oofs_nd_count(b)) {
        next = oofs_get32le(b);
        if (!next)
            return OOFS_ENOENT;
        err = oofs_bt_read(v, t, next, b, 1);
        if (err)
            return err;
        i = 0;
        if (oofs_key_cmp(t, oofs_nd_rec(b, N, 0), key) <= 0)
            return OOFS_ECORRUPT;
    }
    *rec = oofs_nd_rec(b, N, i);
    *len = oofs_nd_len(b, N, i);
    return OOFS_OK;
}

/* v->rec gets the index record for node k: k's first key, then k. */
static void separator(struct oofs *v, const struct oofs_tree *t, uint8_t *b, uint32_t k)
{
    const uint8_t *r = oofs_nd_rec(b, OOFS_NSIZE(v), 0);
    uint16_t K = oofs_key_size(t, r);

    memcpy(v->rec, r, K);
    oofs_put32le(v->rec + K, k);
    v->rec_len = (uint16_t)(K + 4);
}

/* Choose where to cut n records, of sizes size(0..n-1) with offsets, totalling total bytes, so that both parts fit
 * and the larger is least: the count that goes left, or 0 if no cut fits. */
struct cut {
    uint8_t *a, *b;                 /* the sequence: a's records, then b's; or a's with v->rec at pos */
    uint16_t na, pos, extra;        /* extra: v->rec's size at pos, 0 if none */
};

static uint16_t vsize(const struct cut *s, uint16_t N, uint16_t i)
{
    if (s->extra) {
        if (i == s->pos)
            return s->extra;
        return (uint16_t)(oofs_nd_len(s->a, N, (uint16_t)(i > s->pos ? i - 1 : i)) + 2);
    }
    if (i < s->na)
        return (uint16_t)(oofs_nd_len(s->a, N, i) + 2);
    return (uint16_t)(oofs_nd_len(s->b, N, (uint16_t)(i - s->na)) + 2);
}

static uint16_t choose_cut(const struct cut *s, uint16_t N, uint16_t n, uint32_t total)
{
    uint32_t left = 0, cap = capacity(N), best_max = 0xFFFFFFFFUL, m;
    uint16_t k, best = 0;

    for (k = 1; k < n; k++) {
        left += vsize(s, N, (uint16_t)(k - 1));
        if (left > cap)
            break;
        if (total - left > cap)
            continue;
        m = left > total - left ? left : total - left;
        if (m < best_max) {
            best_max = m;
            best = k;
        }
    }
    return best;
}

/* Node p->node (in a, its change made but v->rec at pos, which doesn't fit) splits: a new node after it takes the
 * upper part. v->rec then holds the separator for the new node. CLIMB, or STOP when the root split and a new root
 * was made. */
static int split(struct oofs *v, struct oofs_tree *t, uint16_t h, uint16_t pos)
{
    uint16_t N = OOFS_NSIZE(v), n, cut, K;
    uint8_t *a = v->node, *b = v->node2;
    struct oofs_path *p = &v->path[h - 1];
    struct cut s;
    uint32_t m, nx, r;
    int err;

    if (h == t->depth && t->depth >= OOFS_MAX_DEPTH)
        return OOFS_ECORRUPT;           /* the balance rule keeps a sound tree well under this */
    n = oofs_nd_count(a);
    s.a = a;
    s.b = 0;
    s.na = n;
    s.pos = pos;
    s.extra = (uint16_t)(v->rec_len + 2);
    cut = choose_cut(&s, N, (uint16_t)(n + 1), (uint32_t)oofs_nd_used(a, N) + s.extra);
    if (!cut)
        return OOFS_ECORRUPT;
    err = oofs_node_alloc(v, t, &m);
    if (err)
        return err == OOFS_ENOSPC ? OOFS_ECORRUPT : err;     /* reserved before the change began */
    oofs_nd_init(b, N, a[8], a[9]);
    if (cut <= pos) {
        oofs_nd_move(a, cut, (uint16_t)(n - cut), b, 0, N);
        err = oofs_nd_insert(b, N, (uint16_t)(pos - cut), v->rec, v->rec_len);
    } else {
        oofs_nd_move(a, (uint16_t)(cut - 1), (uint16_t)(n - cut + 1), b, 0, N);
        err = oofs_nd_insert(a, N, pos, v->rec, v->rec_len);
    }
    if (err)
        return OOFS_ECORRUPT;
    nx = oofs_get32le(a);
    oofs_put32le(b, nx);
    oofs_put32le(b + 4, p->node);
    oofs_put32le(a, m);
    if (nx)
        err = oofs_node_link(v, t, nx, 4, m);
    else if (h == 1)
        t->last_leaf = m;
    if (!err)
        err = oofs_node_write(v, t, p->node, a);
    if (!err)
        err = oofs_node_write(v, t, m, b);
    if (err)
        return err;
    separator(v, t, b, m);
    if (h < t->depth)
        return CLIMB;

    /* the root split: a new root over the two */
    err = oofs_node_alloc(v, t, &r);
    if (err)
        return err == OOFS_ENOSPC ? OOFS_ECORRUPT : err;
    oofs_nd_init(b, N, OOFS_NK_INDEX, (uint8_t)(h + 1));
    K = oofs_key_size(t, oofs_nd_rec(a, N, 0));
    err = oofs_nd_insert(b, N, 0, oofs_nd_rec(a, N, 0), (uint16_t)(K + 4));    /* a's first record is longer */
    if (!err) {
        oofs_put32le(oofs_nd_rec(b, N, 0) + K, p->node);
        err = oofs_nd_insert(b, N, 1, v->rec, v->rec_len);
    }
    if (err)
        return OOFS_ECORRUPT;
    err = oofs_node_write(v, t, r, b);
    if (err)
        return err;
    t->root = r;
    t->depth++;
    t->dirty = 1;
    return STOP;
}

/* Node x (in buf, written), alone under its parent and empty, leaves its level's chain and is freed. */
static int unlink_node(struct oofs *v, struct oofs_tree *t, uint16_t h, uint32_t x, const uint8_t *buf)
{
    uint32_t nx = oofs_get32le(buf), pv = oofs_get32le(buf + 4);
    int err = OOFS_OK;

    if (pv)
        err = oofs_node_link(v, t, pv, 0, nx);
    else if (h == 1)
        t->first_leaf = nx;
    if (!err && nx)
        err = oofs_node_link(v, t, nx, 4, pv);
    else if (!err && h == 1)
        t->last_leaf = pv;
    if (!err)
        err = oofs_node_free(v, t, x);
    t->dirty = 1;
    return err;
}

/* Node p->node (in v->node, written) is under its minimum. Merge it with a neighbour under the same parent, or
 * share records with one (if borrow), or leave it. CLIMB with the parent's change in *pos, *del, *ins and v->rec,
 * or STOP. */
static int rebalance(struct oofs *v, struct oofs_tree *t, uint16_t h, uint8_t borrow, uint16_t *pos, uint8_t *del,
                     uint8_t *ins)
{
    uint16_t N = OOFS_NSIZE(v), nl, nr, cut;
    struct oofs_path *p = &v->path[h - 1], *up = &v->path[h];
    uint32_t sib = p->left ? p->left : p->right, ln, rn, nx, total;
    uint8_t *a = v->node, *L, *R;
    uint16_t ridx;
    struct cut s;
    int err;

    if (!sib) {
        if (oofs_nd_count(a))
            return STOP;
        err = unlink_node(v, t, h, p->node, a);
        if (err)
            return err;
        *pos = up->idx;
        *del = 1;
        *ins = 0;
        return CLIMB;
    }
    err = oofs_bt_read(v, t, sib, v->node2, h);
    if (err)
        return err;
    if (sib == p->left) {
        L = v->node2; ln = sib; R = a; rn = p->node; ridx = up->idx;
    } else {
        L = a; ln = p->node; R = v->node2; rn = sib; ridx = (uint16_t)(up->idx + 1);
    }
    if (oofs_get32le(L) != rn || oofs_get32le(R + 4) != ln)
        return OOFS_ECORRUPT;
    nl = oofs_nd_count(L);
    nr = oofs_nd_count(R);
    total = (uint32_t)oofs_nd_used(L, N) + oofs_nd_used(R, N);
    if (total <= capacity(N)) {
        /* merge: the right node's records join the left's, and the right node goes */
        oofs_nd_move(R, 0, nr, L, nl, N);
        nx = oofs_get32le(R);
        oofs_put32le(L, nx);
        err = OOFS_OK;
        if (nx)
            err = oofs_node_link(v, t, nx, 4, ln);
        else if (h == 1)
            t->last_leaf = ln;
        if (!err)
            err = oofs_node_write(v, t, ln, L);
        if (!err)
            err = oofs_node_free(v, t, rn);
        if (err)
            return err;
        t->dirty = 1;
        *pos = ridx;
        *del = 1;
        *ins = 0;
        return CLIMB;
    }
    if (!borrow)
        return STOP;
    /* share: the cut that best evens them; the right node's first key changes, so its index record does */
    s.a = L;
    s.b = R;
    s.na = nl;
    s.pos = 0;
    s.extra = 0;
    cut = choose_cut(&s, N, (uint16_t)(nl + nr), total);
    if (!cut || cut == nl)
        return STOP;
    if (cut < nl)
        oofs_nd_move(L, cut, (uint16_t)(nl - cut), R, 0, N);
    else
        oofs_nd_move(R, 0, (uint16_t)(cut - nl), L, nl, N);
    err = oofs_node_write(v, t, ln, L);
    if (!err)
        err = oofs_node_write(v, t, rn, R);
    if (err)
        return err;
    separator(v, t, R, rn);
    *pos = ridx;
    *del = 1;
    *ins = 1;
    return CLIMB;
}

/* The root, in v->node and written, may have become an index node of one child (the child becomes the root) or
 * empty (the tree is). */
static int shrink_root(struct oofs *v, struct oofs_tree *t)
{
    uint16_t N = OOFS_NSIZE(v);
    uint32_t child;
    int err;

    for (;;) {
        if (oofs_nd_count(v->node) == 0) {
            err = oofs_node_free(v, t, t->root);
            t->root = t->first_leaf = t->last_leaf = 0;
            t->depth = 0;
            t->dirty = 1;
            return err;
        }
        if (t->depth < 2 || oofs_nd_count(v->node) != 1)
            return OOFS_OK;
        child = child_of(t, oofs_nd_rec(v->node, N, 0));
        err = oofs_node_free(v, t, t->root);
        if (err)
            return err;
        t->root = child;
        t->depth--;
        t->dirty = 1;
        err = oofs_bt_read(v, t, child, v->node, t->depth);
        if (err)
            return err;
        if (oofs_get32le(v->node) || oofs_get32le(v->node + 4))
            return OOFS_ECORRUPT;       /* the only node at its height has no neighbours */
    }
}

/* One change at height h, at v->path[h - 1].node: remove the record at pos (del), then put v->rec there (ins);
 * then whatever that causes above. */
static int apply(struct oofs *v, struct oofs_tree *t, uint16_t h, uint16_t pos, uint8_t del, uint8_t ins,
                 uint8_t borrow)
{
    uint16_t N = OOFS_NSIZE(v), n;
    uint8_t *a = v->node;
    struct oofs_path *p;
    int r, err;

    for (;;) {
        if (h > t->depth)
            return OOFS_ECORRUPT;
        p = &v->path[h - 1];
        err = oofs_bt_read(v, t, p->node, a, h);
        if (err)
            return err;
        n = oofs_nd_count(a);
        if (pos > n || (del && pos == n))
            return OOFS_ECORRUPT;
        if (del)
            oofs_nd_remove(a, N, pos);
        if (ins && oofs_nd_room(a, N) < v->rec_len + 2) {
            r = split(v, t, h, pos);
            if (r != CLIMB)
                return r;
            pos = (uint16_t)(v->path[h].idx + 1);
            del = 0;
            h++;
            continue;
        }
        if (ins && oofs_nd_insert(a, N, pos, v->rec, v->rec_len))
            return OOFS_ECORRUPT;
        err = oofs_node_write(v, t, p->node, a);
        if (err)
            return err;
        if (h == t->depth)
            return shrink_root(v, t);
        if (!del || oofs_nd_used(a, N) >= minimum(t, N, h))
            return OOFS_OK;
        r = rebalance(v, t, h, borrow, &pos, &del, &ins);
        if (r != CLIMB)
            return r;
        h++;
    }
}

/* The leftmost index node at each height keeps the tree's least key as its first (the spec's rule). When the
 * least key changes, each is rewritten. Its length can't change in OOFS: the catalog's least record is the root
 * folder's, (0, empty), never removed, and the extents tree's keys are all 10 bytes. */
static int fix_least(struct oofs *v, struct oofs_tree *t)
{
    uint16_t N = OOFS_NSIZE(v), h, K;
    uint32_t k;
    uint8_t *r;
    int err;

    if (t->depth < 2)
        return OOFS_OK;
    err = oofs_bt_read(v, t, t->first_leaf, v->node, 1);
    if (err)
        return err;
    r = oofs_nd_rec(v->node, N, 0);
    K = oofs_key_size(t, r);
    memcpy(v->rec, r, K);
    k = t->root;
    for (h = t->depth; h > 1; h--) {
        err = oofs_bt_read(v, t, k, v->node, h);
        if (err)
            return err;
        r = oofs_nd_rec(v->node, N, 0);
        if (oofs_key_cmp(t, r, v->rec)) {
            if (oofs_key_size(t, r) != K)
                return OOFS_ECORRUPT;
            memcpy(r, v->rec, K);
            err = oofs_node_write(v, t, k, v->node);
            if (err)
                return err;
        }
        k = child_of(t, r);
    }
    return OOFS_OK;
}

/* After a change at the leaves: the least key, the header record. */
static int finish(struct oofs *v, struct oofs_tree *t, int err, uint8_t least)
{
    if (!err && least && t->root)
        err = fix_least(v, t);
    if (!err)
        err = oofs_tree_flush(v, t);
    return err;
}

/* A change may begin: the volume writable, and the overflow record in hand forgotten if this is its tree. */
static int writable(struct oofs *v, const struct oofs_tree *t)
{
    if (!v->mounted)
        return OOFS_EBUSY;
    oofs_forget(v);
    if (t->tree == OOFS_TREE_EXTENTS)
        v->xc.valid = 0;
    return v->mounted == 2 ? OOFS_OK : OOFS_EROFS;
}

int oofs_bt_insert(struct oofs *v, struct oofs_tree *t, const uint8_t *rec, uint16_t len)
{
    uint16_t N = OOFS_NSIZE(v);
    uint32_t k;
    uint8_t least;
    int err = writable(v, t), r;

    if (err)
        return err;
    if (len > OOFS_REC_MAX || len < 6 || (len & 1) || oofs_key_size(t, rec) > len)
        return OOFS_EINVAL;
    err = oofs_tree_reserve(v, t, (uint32_t)t->depth + 1);
    if (err)
        return err;
    if (rec != v->rec)
        memcpy(v->rec, rec, len);
    v->rec_len = len;
    if (!t->root) {
        err = oofs_node_alloc(v, t, &k);
        if (err)
            return err;
        oofs_nd_init(v->node, N, OOFS_NK_LEAF, 1);
        oofs_nd_insert(v->node, N, 0, v->rec, len);
        err = oofs_node_write(v, t, k, v->node);
        if (err)
            return err;
        t->root = t->first_leaf = t->last_leaf = k;
        t->depth = 1;
        t->records = 1;
        t->dirty = 1;
        return oofs_tree_flush(v, t);
    }
    r = descend(v, t, v->rec, v->node);
    if (r < 0)
        return r;
    if (r)
        return OOFS_EEXIST;
    least = v->path[0].node == t->first_leaf && v->path[0].idx == 0;
    err = apply(v, t, 1, v->path[0].idx, 0, 1, 1);
    if (!err) {
        t->records++;
        t->dirty = 1;
    }
    return finish(v, t, err, least);
}

int oofs_bt_delete(struct oofs *v, struct oofs_tree *t, const uint8_t *key)
{
    uint8_t least, borrow = 1;
    int err = writable(v, t), r;

    if (err)
        return err;
    /* A delete needs a new node only when a borrow lengthens a parent's key past its room. When the tree can't
     * grow (the volume is full), it merges but doesn't borrow, and so needs none. */
    err = oofs_tree_reserve(v, t, (uint32_t)t->depth + 1);
    if (err == OOFS_ENOSPC)
        borrow = 0;
    else if (err)
        return err;
    r = descend(v, t, key, v->node);
    if (r < 0)
        return r;
    if (!r)
        return OOFS_ENOENT;
    least = v->path[0].node == t->first_leaf && v->path[0].idx == 0;
    err = apply(v, t, 1, v->path[0].idx, 1, 0, borrow);
    if (!err) {
        t->records--;
        t->dirty = 1;
    }
    return finish(v, t, err, least);
}

int oofs_bt_replace(struct oofs *v, struct oofs_tree *t, const uint8_t *rec, uint16_t len)
{
    uint16_t N = OOFS_NSIZE(v);
    uint8_t least;
    int err = writable(v, t), r;

    if (err)
        return err;
    if (len > OOFS_REC_MAX || len < 6 || (len & 1) || oofs_key_size(t, rec) > len)
        return OOFS_EINVAL;
    err = oofs_tree_reserve(v, t, (uint32_t)t->depth + 1);
    if (err)
        return err;
    if (rec != v->rec)
        memcpy(v->rec, rec, len);
    v->rec_len = len;
    r = descend(v, t, v->rec, v->node);
    if (r < 0)
        return r;
    if (!r)
        return OOFS_ENOENT;
    if (oofs_nd_len(v->node, N, v->path[0].idx) == len) {
        memcpy(oofs_nd_rec(v->node, N, v->path[0].idx), v->rec, len);
        return oofs_node_write(v, t, v->path[0].node, v->node);
    }
    least = v->path[0].node == t->first_leaf && v->path[0].idx == 0;
    return finish(v, t, apply(v, t, 1, v->path[0].idx, 1, 1, 1), least);
}
