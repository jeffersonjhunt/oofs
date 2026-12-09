/* oofs_int.h: liboofs's internals, shared by its modules and the white-box tests. Not an interface: nothing
 * outside lib/ and tests/ includes it.
 *
 * The node layer (node.c): a node in a buffer (spec/format.md, "The node's layout"), a node read and written
 * through its tree's extents, the tree's header record, the node map and map nodes, and growing a tree.
 * The B-tree (btree.c): search, insert, delete and replace, without recursion: a walk keeps its path in
 * v->path, one entry a height, at most OOFS_MAX_DEPTH.
 * The catalog's record builders (catalog.c), which mkfs uses for the new volume's root leaf.
 * fsck's walk of the trees and the catalog (walk.c).
 * Streams (stream.c): a stream's blocks found, grown and shrunk through its record's (or the header's) extents and
 * the extents overflow tree, and its bytes read, written and zeroed. Files (file.c). fsck's streams, overflow
 * records and bitmap (own.c). */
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

/* The accessors as plain loads and stores, on a little-endian CPU that takes a word at any address: the 65C816. */
#if defined(__OOCC_LARGE__)
#define oofs_get16le(p)     (*(const uint16_t *)(p))
#define oofs_get32le(p)     (*(const uint32_t *)(p))
#define oofs_put16le(p, x)  ((void)(*(uint16_t *)(p) = (x)))
#define oofs_put32le(p, x)  ((void)(*(uint32_t *)(p) = (x)))
#endif

/* What the context remembers between calls forgotten (oofs.h's struct oofs, "What is remembered"; dev.c). */
void oofs_forget(struct oofs *v);
/* 1 if a call may remember, and use what is remembered: a mounted volume, and no transaction open. */
#define OOFS_REMEMBER(v)    ((v)->remember && !(v)->tx_depth)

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
int oofs_node_lba(struct oofs *v, const struct oofs_tree *t, uint32_t k, uint32_t s, uint32_t *lba,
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

/* ---- Streams (stream.c) ---- */
/* A stream in hand: its owner and fork, its blocks, and the extents its record (or the header) holds. The
 * catalog is id 2 with the header's 8; the extents tree, id 3, has the header's 8 and no overflow. */
struct oofs_stream {
    uint32_t id;
    uint32_t blocks;
    struct oofs_extent *slot;
    uint8_t  fork, nslots;
};
#define OOFS_POS_LAST 0xFFFFFFFFUL      /* a position past every stream's last */

/* The blocks a length needs: ceil(length / B). */
uint32_t oofs_len_blocks(const struct oofs *v, uint32_t length);
/* Forget the overflow record and extents-tree sector in hand (the extents tree changed, or a new volume). */
void oofs_xc_forget(struct oofs *v);
/* The overflow record of (id, fork) with the greatest position <= pos, read a sector at a time: 0 with its
 * position in *rpos and its extents in e (8), OOFS_ENOENT if (id, fork) has none there, or OOFS_ECORRUPT. */
int oofs_ext_floor(struct oofs *v, uint32_t id, uint8_t fork, uint32_t pos, uint32_t *rpos, struct oofs_extent *e);
/* Stream block b: the volume block and the blocks contiguous from it in the stream. */
int oofs_stream_map(struct oofs *v, const struct oofs_stream *s, uint32_t b, uint32_t *blk, uint32_t *run);
/* Grow the stream to nb blocks, from the bitmap near its last extent. OOFS_ENOSPC leaves it grown as far as it
 * got (s->blocks). The record's (or header's) extents change in s->slot; the caller writes them. */
int oofs_stream_grow(struct oofs *v, struct oofs_stream *s, uint32_t nb);
/* Add the run start, count (taken from the bitmap) at the stream's end: its last extent lengthened if they meet,
 * else a new extent in the record or in an overflow record. */
int oofs_stream_add(struct oofs *v, struct oofs_stream *s, uint32_t start, uint32_t count);
/* Shrink the stream to nb blocks: the blocks past freed, overflow records past deleted or cut. */
int oofs_stream_trim(struct oofs *v, struct oofs_stream *s, uint32_t nb);
/* The stream's bytes: read n at pos into buf (OOFS_IO_READ), write them (OOFS_IO_WRITE: a sector written in
 * part keeps its other bytes up to limit and zeroes those from limit), or zero them (OOFS_IO_ZERO; buf unused). */
#define OOFS_IO_READ  0
#define OOFS_IO_WRITE 1
#define OOFS_IO_ZERO  2
int oofs_stream_io(struct oofs *v, const struct oofs_stream *s, uint32_t pos, uint32_t n, uint8_t *buf,
                   uint8_t mode, uint32_t limit);

/* ---- Files (file.c), for the attribute stream's items (attr.c) ---- */
/* f's stream from its record: s (its extents in v->slots) and its length. */
int oofs_file_load(struct oofs *v, const struct oofs_file *f, struct oofs_stream *s, uint32_t *length);
/* The stream changed: its length and extents back in the record, the data's modification date (the data fork's
 * only), ARCHIVED and the flags in clear cleared, the parent folder's and the volume's change counters up. */
int oofs_file_store(struct oofs *v, const struct oofs_file *f, const struct oofs_stream *s, uint32_t length,
                    uint16_t clear);
/* Zeros over the rest of the stream's last block past length, when that block is new (its index >= old). */
int oofs_file_zero_tail(struct oofs *v, const struct oofs_stream *s, uint32_t length, uint32_t old);

/* ---- The catalog, for files (catalog.c) ---- */
/* The record of id, through its thread: left in v->node (v->path[0]), *rec its bytes and *data its fields. */
int oofs_cat_find(struct oofs *v, uint32_t id, uint8_t **rec, uint8_t **data);
/* Set id's type and creator (either 0: kept), as oofs_set does. */
int oofs_cat_set_codes(struct oofs *v, uint32_t id, const uint8_t *type, const uint8_t *creator);
/* Folder id's change counter up by one (a listing's field of an entry changed). */
int oofs_cat_bump(struct oofs *v, uint32_t id);
/* Free both streams of a record whose fields were at d (copied first: the record is gone). */
int oofs_free_streams(struct oofs *v, uint32_t id, uint16_t kind, const uint8_t *d);

/* ---- The intent log (log.c) ---- */
/* The log's place and size from v->hdr, and no transaction; oofs_log_off: no log in use. */
void oofs_log_setup(struct oofs *v);
void oofs_log_off(struct oofs *v);
/* The log's committed transactions found, in order up to the first that fails its checks or its CRC: their
 * sectors become log_map's, counted in v->log_replayed. */
int  oofs_log_scan(struct oofs *v);
/* Every committed transaction written to its place, and the log emptied (the next generation). */
int  oofs_log_checkpoint(struct oofs *v);
/* The log emptied without writing anything home: its header given the next generation (fsck.oofs -y, for a log
 * that names a sector it can't). */
int  oofs_log_reset(struct oofs *v);
/* A read of count sectors at lba (in buf) gets the log's latest copy of any it holds. */
int  oofs_log_overlay(struct oofs *v, uint32_t lba, uint32_t count, uint8_t *buf);
/* A write outside a transaction makes the log's copies of its sectors stale: forgotten. */
void oofs_log_forget(struct oofs *v, uint32_t lba, uint32_t count);
/* A write in a transaction: to the log. OOFS_ENOSPC when the log can't hold it (tx_full). */
int  oofs_log_write(struct oofs *v, uint32_t lba, uint32_t count, const uint8_t *buf);
/* Open a transaction (or join the one open); close it: committed if keep (and nothing inside failed), else
 * undone. A transaction that outgrew the log is undone, the log emptied, and OOFS_EAGAIN returned (OOFS_ENOSPC
 * if the log was empty already): a single call runs again (OOFS_TX). */
int  oofs_tx_begin(struct oofs *v);
int  oofs_tx_end(struct oofs *v, int err, int keep);
/* A public call that changes the volume, as one transaction: run again once if the log was full. */
#define OOFS_TX(v, err, call, keep) do {                                    \
        int tx_try_ = 0;                                                   \
        do {                                                               \
            err = oofs_tx_begin(v);                                        \
            if (!err) {                                                    \
                err = (call);                                              \
                err = oofs_tx_end(v, err, keep);                           \
            }                                                              \
        } while (err == OOFS_EAGAIN && !tx_try_++);                        \
        if (err == OOFS_EAGAIN)                                            \
            err = OOFS_ENOSPC;                                             \
    } while (0)
/* Both trees' header nodes read again (mount.c). */
int  oofs_trees_load(struct oofs *v);

/* ---- fsck's findings (check.c, walk.c, own.c) ---- */
struct oofs_chk {
    struct oofs *v;
    oofs_report_fn report;
    void *user;
    struct oofs_check_result *r;
    uint8_t  repair;                /* OOFS_CHK_REPAIR given */
    /* what the walk found */
    uint32_t max_id, files, folders;
    uint32_t claimed;               /* overflow records on a stream's chain */
    uint32_t entries_bad;           /* folders' entries found wrong, with repair asked: mended after the walk */
    uint32_t flags_bad;             /* records' flags that can't be, with repair asked: mended by oofs_chk_attrs */
    uint8_t  cat_walked;            /* the catalog was walked to its end */
};
void oofs_chk_fixed(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b);
/* A stream's extents (n in e, from its record or the header) against its length and the volume, then its
 * overflow records in order: errors reported, the records on its chain counted in c->claimed. what names it
 * ("file %lu's data", with id). */
void oofs_chk_stream(struct oofs_chk *c, uint32_t id, uint8_t fork, const struct oofs_extent *e, uint8_t n,
                     uint32_t length);
/* The extents tree's records: their owner (orphans reported, or with repair and trusted deleted), and those owned
 * but on no stream's chain. */
int oofs_chk_overflow(struct oofs_chk *c, uint8_t trusted);
/* Every record's attribute stream against the format's rules, and CUSTOM_ICON against its ICON item (attr.c):
 * errors reported, or with repair mended: a wrong count set, a stream that breaks a rule dropped (its blocks and
 * overflow records left for the passes after), CUSTOM_ICON cleared, and the flags the walk noted (a reserved bit,
 * BUNDLE on a file) cleared. Run on a volume otherwise sound. */
int oofs_chk_attrs(struct oofs_chk *c);
/* Each folder's entries counted again and set (repair, after a walk found some wrong). */
int oofs_chk_mend_entries(struct oofs_chk *c);
/* The bitmap against what owns each block: the reserved areas, both trees, every stream; doubly owned blocks
 * reported; with repair (and trusted), stray bits cleared and missing ones set. The free blocks in *zeros. */
int oofs_chk_bitmap(struct oofs_chk *c, uint8_t trusted, uint32_t *zeros);
void oofs_chk_info(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b);
void oofs_chk_error(struct oofs_chk *c, const char *fmt, uint32_t a, uint32_t b);
/* Walk a tree (its header node checked by oofs_tree_load): the map and map nodes, every node at every height,
 * the order of the keys, the links, every record found again by a search, and for the catalog every record's
 * form, its thread, and each folder's entries. */
int oofs_walk_tree(struct oofs_chk *c, struct oofs_tree *t);

#endif
