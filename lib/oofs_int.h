/* oofs_int.h: liboofs's internals, shared by its modules and the white-box tests. Not an interface: nothing
 * outside lib/ and tests/ includes it.
 *
 * The node layer (node.c): a node in a buffer (spec/format.md, "The node's layout"), a node read and written
 * through its tree's extents, the tree's header record, the node map and map nodes, and growing a tree.
 * The B-tree (btree.c): search, insert, delete and replace, without recursion: a walk keeps its path in
 * v->path, one entry a height, at most OOFS_MAX_DEPTH.
 * The catalog's record builders (catalog.c), which mkfs uses for the new volume's root leaf.
 * fsck's walk of the trees and the catalog (walk.c). */
#ifndef OOFS_INT_H
#define OOFS_INT_H

#include "oofs.h"

#define OOFS_ND_DESC        16      /* the node descriptor's bytes */
#define OOFS_MAP0_OFF       80      /* the header node's map record */

/* A step kept in a frame of its own, so that gcc's inlining of a function called once doesn't add its locals to
 * its caller's frame: the rule of a small stack is per frame (-Wstack-usage=256). */
#if defined(__GNUC__)
#define OOFS_NOINLINE __attribute__((noinline))
#else
#define OOFS_NOINLINE
#endif

/* The node size of the mounted (or checked) volume. */
#define OOFS_NSIZE(v)       ((uint16_t)(1u << (v)->hdr.node_shift))

/* ---- A node in a buffer of N bytes (no I/O) ---- */
uint16_t oofs_nd_count(const uint8_t *b);
uint16_t oofs_nd_off(const uint8_t *b, uint16_t N, uint16_t i);     /* record i's offset; i = count: free space */
uint16_t oofs_nd_len(const uint8_t *b, uint16_t N, uint16_t i);     /* record i's length */
uint8_t *oofs_nd_rec(uint8_t *b, uint16_t N, uint16_t i);
uint16_t oofs_nd_used(const uint8_t *b, uint16_t N);                /* records and their offsets, in bytes */
uint16_t oofs_nd_room(const uint8_t *b, uint16_t N);                /* free bytes */
void     oofs_nd_init(uint8_t *b, uint16_t N, uint8_t kind, uint8_t height);
/* Insert len bytes as record i: OOFS_ENOSPC if they don't fit (with their offset), OOFS_EINVAL if len is odd. */
int      oofs_nd_insert(uint8_t *b, uint16_t N, uint16_t i, const uint8_t *rec, uint16_t len);
void     oofs_nd_remove(uint8_t *b, uint16_t N, uint16_t i);
/* Move records from to from + cnt - 1 of src into dst as its records at, at + 1, ...; the caller has checked
 * they fit. */
void     oofs_nd_move(uint8_t *src, uint16_t from, uint16_t cnt, uint8_t *dst, uint16_t at, uint16_t N);
/* The offsets' rules: record 0 at 16, rising, even, the free space inside the node. 1 if they hold. */
int      oofs_nd_valid(const uint8_t *b, uint16_t N);

/* ---- A tree on the volume ---- */
/* The tree's extents and length in the volume header. */
const struct oofs_extent *oofs_tree_extents(const struct oofs *v, uint8_t tree, uint32_t *length);
/* Read the tree's header node (into v->node) and check it: 0, or OOFS_ECORRUPT with a reason, or OOFS_EIO. */
int oofs_tree_load(struct oofs *v, uint8_t tree, struct oofs_tree *t, const char **why);
/* Write the tree's header record if it changed (the first sector of node 0). */
int oofs_tree_flush(struct oofs *v, struct oofs_tree *t);
/* The LBA of sector s of node k, and how many sectors from there are contiguous in the node. */
int oofs_node_lba(const struct oofs *v, const struct oofs_tree *t, uint32_t k, uint32_t s, uint32_t *lba,
                  uint32_t *run);
int oofs_node_read(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *buf);
int oofs_node_write(struct oofs *v, const struct oofs_tree *t, uint32_t k, const uint8_t *buf);
/* Set node k's next (field 0) or prev (field 4) link, through the sector buffer. */
int oofs_node_link(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t field, uint32_t to);
/* Node k's map bit. */
int oofs_map_get(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *bit);
/* Take the first free node (its map bit set), or give one back. Neither grows the tree. */
int oofs_node_alloc(struct oofs *v, struct oofs_tree *t, uint32_t *k);
int oofs_node_free(struct oofs *v, struct oofs_tree *t, uint32_t k);
/* Grow the tree by at least nodes nodes, from the bitmap; OOFS_ENOSPC if the volume or the header's 8 extents
 * can't hold them. */
int oofs_tree_grow(struct oofs *v, struct oofs_tree *t, uint32_t nodes);
/* Make sure the tree has need free nodes, growing it if not. */
int oofs_tree_reserve(struct oofs *v, struct oofs_tree *t, uint32_t need);
/* The nodes the header's map record covers, and each map node's. */
uint32_t oofs_map0_bits(uint16_t N);
uint32_t oofs_mapn_bits(uint16_t N);

/* ---- The B-tree ---- */
uint16_t oofs_key_size(const struct oofs_tree *t, const uint8_t *key);   /* the key's stored size, with its pad */
int      oofs_key_cmp(const struct oofs_tree *t, const uint8_t *a, const uint8_t *b);
/* Read node k, expecting height h, and check its layout and each record's key: 0 or OOFS_ECORRUPT. */
int oofs_bt_read(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint8_t *buf, uint16_t h);
/* Find key: 0 with *rec and *len the record in buf (the leaf, at v->path[0]), or OOFS_ENOENT. */
int oofs_bt_search(struct oofs *v, struct oofs_tree *t, const uint8_t *key, uint8_t *buf, uint8_t **rec,
                   uint16_t *len);
/* The first record whose key is greater than key: 0 with *rec and *len in buf, or OOFS_ENOENT. */
int oofs_bt_next(struct oofs *v, struct oofs_tree *t, const uint8_t *key, uint8_t *buf, uint8_t **rec,
                 uint16_t *len);
/* Insert a record (its key first): OOFS_EEXIST if the key is there. */
int oofs_bt_insert(struct oofs *v, struct oofs_tree *t, const uint8_t *rec, uint16_t len);
/* Delete the record with this key: OOFS_ENOENT if none. */
int oofs_bt_delete(struct oofs *v, struct oofs_tree *t, const uint8_t *key);
/* Replace the record with rec's key by rec, whatever its new length: OOFS_ENOENT if none. */
int oofs_bt_replace(struct oofs *v, struct oofs_tree *t, const uint8_t *rec, uint16_t len);

/* ---- The catalog's records ---- */
/* The key (parent, name folded and ordered) at k; its stored size. cm, if not 0, gets the case map (zeroed
 * first: oofs_case_size bytes). */
uint16_t oofs_cat_key(uint8_t *k, uint32_t parent, const uint8_t *name, uint8_t n, uint8_t *cm);
uint16_t oofs_case_size(uint8_t n);
/* A folder or file record with its fields zero but kind, id, the three dates and (a folder's) change 1: its
 * length. The name as typed; parent 0 and n 0 make the root's. */
uint16_t oofs_cat_record(uint8_t *r, uint32_t parent, const uint8_t *name, uint8_t n, uint16_t kind, uint32_t id,
                         uint32_t date);
/* A thread for id: its record is (parent, the key name kn of n places). Its length. */
uint16_t oofs_cat_thread(uint8_t *r, uint32_t id, uint16_t target_kind, uint32_t parent, const uint8_t *kn,
                         uint8_t n);

/* ---- fsck's findings (check.c, walk.c) ---- */
struct oofs_chk {
    struct oofs *v;
    oofs_report_fn report;
    void *user;
    struct oofs_check_result *r;
    /* what the walk found */
    uint32_t max_id, files, folders;
    uint8_t  cat_walked;            /* the catalog was walked to its end */
};
void oofs_chk_info(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b);
void oofs_chk_error(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b);
/* Walk a tree (its header node checked by oofs_tree_load): the map and map nodes, every node at every height,
 * the order of the keys, the links, every record found again by a search, and for the catalog every record's
 * form, its thread, and each folder's entries. */
int oofs_walk_tree(struct oofs_chk *c, struct oofs_tree *t);

#endif
