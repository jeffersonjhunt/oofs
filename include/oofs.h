/* oofs.h: liboofs, the OOFS driver's library. Stages F1 (the base), F2 (the catalog) and F3 (files).
 *
 * The rules (README.md, "Rules for the C"): C99 with no floating point, variable-length arrays or recursion; no
 * malloc (the caller gives a context holding the buffers); on-disk bytes only through the accessors; a small
 * stack; the block device and the clock as callbacks; errors as return codes. The format is spec/format.md,
 * version 1 (frozen; version 0's layout, which this library no longer reads).
 *
 * F1 has: the error codes, the accessors, CRC-32, FAT dates, the name rules, the block device and clock callbacks,
 * the volume header and its alternate, the bitmap, making a volume (oofs_mkfs), mount and unmount as far as the
 * header and the bitmap go, and the checks fsck.oofs makes of those (oofs_check).
 *
 * F2 adds: the B-tree nodes and the trees (lib/node.c, lib/btree.c, internal: lib/oofs_int.h), the catalog's
 * records and threads with lookup by name, by ID and by path, create, remove, rename and move, readdir and the
 * counters (lib/catalog.c), and fsck's walk of both trees and the catalog (lib/walk.c).
 *
 * F3 adds: streams (lib/stream.c: a file's data and attribute streams and the catalog itself, their first extents
 * in the record or the header and the rest in the extents overflow tree), files (lib/file.c: open by ID, read,
 * write, truncate; delete with data in oofs_remove), and fsck's checks of every stream, every overflow record and
 * the bitmap as exactly what is owned (lib/own.c).
 *
 * F4 adds: oofs_set, a record's flags, dates, type, creator and Finder info changed in place (lib/catalog.c), for
 * the FUSE driver's setattr (fuse/).
 *
 * F5 adds: the attribute stream's items (lib/attr.c), types by extension (lib/types.c, from the registry), the
 * flags' rules in oofs_set, and fsck's checks of every attribute stream's items and of the flags.
 *
 * F6 adds: crash safety (lib/log.c): every change is a transaction in the intent log, replayed at mount; a group
 * of calls made one transaction (oofs_begin, oofs_end); and the durability promise, at oofs_sync below.
 *
 * F7 adds: OO-Single's footer and metadata (lib/single.c), the manifest's parser (lib/manifest.c), and the
 * attribute stream's checks on bytes in memory (lib/attr.c), for the oofs command (cmd/).
 */
#ifndef OOFS_H
#define OOFS_H

#include <stdint.h>

#define OOFS_VERSION        1       /* the format version this library reads and writes, and no other */
#define OOFS_SECTOR         512     /* the block device's sector, in bytes */
#define OOFS_SECTOR_SHIFT   9
#define OOFS_HDR_SECTOR     2       /* the primary header: bytes 1024-1535 of the volume */
#define OOFS_HDR_SIZE       512
#define OOFS_MAX_DEPTH      16      /* a B-tree's greatest depth */
#define OOFS_FIRST_ID       16      /* the first ID a file or folder gets */
#define OOFS_VOLNAME_MAX    63
#define OOFS_NAME_MAX       255
#define OOFS_BLOCK_SHIFT_MIN 9
#define OOFS_BLOCK_SHIFT_MAX 16
#define OOFS_NODE_SHIFT_MIN 11
#define OOFS_NODE_SHIFT_MAX 13
#define OOFS_NODE_MAX       8192
#define OOFS_HDR_EXTENTS    8       /* extents a tree keeps in the volume header */
#define OOFS_NODE_BUFS      2       /* node buffers the context needs (oofs_init) */
#define OOFS_REC_MAX        392     /* the largest record: a catalog leaf record with a 255-character name */
#define OOFS_KEY_MAX        260     /* the largest key, with its pad */
#define OOFS_EXT_REC        74      /* an extents tree leaf record: its key and 8 extents */
#define OOFS_LENGTH_MAX     0xFFFFFFFFUL    /* a stream's greatest length: 4 GiB - 1 (format.md, point 3) */
#define OOFS_LOG_SLOTS      512     /* the intent log's sectors the library uses at most (format.md, point 46) */
#define OOFS_LOG_INDEX      64      /* the bytes of the index of the log's homes: a bit for each home modulo 512 */
#define OOFS_KEPT           4       /* the files read that the context remembers */

/* A record's streams */
#define OOFS_FORK_DATA      0       /* a file's data */
#define OOFS_FORK_ATTR      1       /* a file's or folder's attribute stream */

/* A record's flags (spec/format.md, "Flags") */
#define OOFS_FL_LOCKED      0x0001u
#define OOFS_FL_HIDDEN      0x0002u
#define OOFS_FL_SYSTEM      0x0004u
#define OOFS_FL_BUNDLE      0x0008u     /* a folder's only */
#define OOFS_FL_CUSTOM_ICON 0x0010u
#define OOFS_FL_ARCHIVED    0x0020u
#define OOFS_FL_KNOWN       0x003Fu

/* volume_flags */
#define OOFS_VF_CLEAN       0x0001u
#define OOFS_VF_LOCKED      0x0002u
#define OOFS_VF_DAMAGED     0x0004u
#define OOFS_VF_KNOWN       0x0007u

/* Reserved IDs */
#define OOFS_ID_NONE        0u
#define OOFS_ID_ROOT        1u
#define OOFS_ID_CATALOG     2u
#define OOFS_ID_EXTENTS     3u
#define OOFS_ID_BITMAP      4u
#define OOFS_ID_LOG         5u

/* B-tree node kinds and tree numbers */
#define OOFS_NK_HEADER      1
#define OOFS_NK_INDEX       2
#define OOFS_NK_LEAF        3
#define OOFS_NK_MAP         4
#define OOFS_TREE_CATALOG   1
#define OOFS_TREE_EXTENTS   2
#define OOFS_CAT_MAX_KEY    260
#define OOFS_EXT_MAX_KEY    10

/* Catalog record kinds */
#define OOFS_KIND_FOLDER    1
#define OOFS_KIND_FILE      2
#define OOFS_KIND_THREAD    3

/* ---- Errors: one set for every driver. 0 is success; each error is negative. ---- */
enum oofs_err {
    OOFS_OK        = 0,
    OOFS_EIO       = -1,   /* the block device failed */
    OOFS_ENOTOOFS  = -2,   /* no OOFS magic where the header should be */
    OOFS_EVERSION  = -3,   /* an OOFS volume of another format version */
    OOFS_ECORRUPT  = -4,   /* the volume breaks a rule of the format */
    OOFS_EINVAL    = -5,   /* a bad argument */
    OOFS_ENOSPC    = -6,   /* no room: no free run, or the volume is too small */
    OOFS_EROFS     = -7,   /* read-only: mounted so, or LOCKED */
    OOFS_EBUSY     = -8,   /* the context is in the wrong state (mounted, not mounted) */
    OOFS_ENAME     = -9,   /* a name the rules refuse (an excluded code, too long, empty) */
    OOFS_EDAMAGED  = -10,  /* the volume is marked DAMAGED: fsck.oofs first */
    OOFS_ERANGE    = -11,  /* a value out of the format's range (a date, a size) */
    OOFS_ENOENT    = -12,  /* no such file or folder */
    OOFS_EEXIST    = -13,  /* the name is taken (in any case) */
    OOFS_ENOTEMPTY = -14,  /* the folder has entries */
    OOFS_ENOTDIR   = -15,  /* a file where a folder is needed */
    OOFS_EFBIG     = -16,  /* past a stream's 4 GiB - 1 */
    OOFS_EISDIR    = -17,  /* a folder where a file is needed */
    OOFS_EAGAIN    = -18   /* a group of calls didn't fit the intent log, now emptied: nothing changed, try again */
};
const char *oofs_strerror(int err);

/* ---- Accessors: little-endian, any offset ---- */
uint16_t oofs_get16le(const uint8_t *p);
uint32_t oofs_get32le(const uint8_t *p);
void     oofs_put16le(uint8_t *p, uint16_t v);
void     oofs_put32le(uint8_t *p, uint32_t v);

/* ---- CRC-32: zlib's (reflected 0xEDB88320, start and final XOR 0xFFFFFFFF). Chain by passing the last result. ---- */
uint32_t oofs_crc32(uint32_t crc, const uint8_t *p, uint32_t n);
/* CRC-32C (Castagnoli), the intent log's, the same way. */
uint32_t oofs_crc32c(uint32_t crc, const uint8_t *p, uint32_t n);
/* (Both are lib/bytes.c's C unless the build defines OOFS_CRC_EXTERN and links its own, to the same values.) */

/* ---- Dates: FAT's packed form, local time ---- */
struct oofs_tm {
    uint16_t year;     /* 1980-2107 */
    uint8_t  month;    /* 1-12 */
    uint8_t  day;      /* 1 to the month's last */
    uint8_t  hour;     /* 0-23 */
    uint8_t  minute;   /* 0-59 */
    uint8_t  second;   /* 0-59; an odd one is rounded down */
};
int  oofs_date_pack(const struct oofs_tm *tm, uint32_t *date);    /* OOFS_ERANGE if a field is out of range */
int  oofs_date_unpack(uint32_t date, struct oofs_tm *tm);         /* OOFS_ERANGE unless a valid date (0 is none) */
int  oofs_date_valid(uint32_t date);                              /* 1 if a valid date, 0 if not (0 is not) */
uint32_t oofs_date_secs(uint32_t date);   /* seconds since 1980-01-01 00:00:00; 0 for no date or an invalid one */

/* ---- Names (spec/order.md): Latin-1, a byte a character ---- */
/* 0 or OOFS_ENAME: 1 to max characters, at most max bytes as UTF-8, no excluded code, not "." or "..". */
int oofs_name_check(const uint8_t *name, uint16_t len, uint16_t max);

/* ---- The callbacks ---- */
/* A block device: 512-byte sectors, a 32-bit LBA counted from the volume's first byte. Each returns 0 or an
 * oofs_err (OOFS_EIO). barrier returns when every write before it is durable. */
struct oofs_dev {
    void    *user;
    int    (*read)(void *user, uint32_t lba, uint32_t count, void *buf);
    int    (*write)(void *user, uint32_t lba, uint32_t count, const void *buf);
    int    (*barrier)(void *user);
    uint32_t sectors;       /* the device's size in sectors (2^32 - 1 at most: a 2 TiB device) */
};

/* The clock: the local time now. Returns 0, or an oofs_err if there is no clock (the dates are then 0). */
typedef int (*oofs_clock_fn)(void *user, struct oofs_tm *tm);

/* ---- The volume header, decoded ---- */
struct oofs_extent { uint32_t start, count; };

struct oofs_hdr {
    uint16_t version;
    uint8_t  block_shift, node_shift, name_encoding, copy;
    uint16_t volume_flags;
    uint32_t total_blocks, free_blocks, next_id, change, file_count, folder_count;
    uint32_t created, modified, checked;
    uint8_t  writer[4];
    uint32_t reserved34;
    uint32_t bitmap_start, bitmap_blocks, log_start, log_blocks;
    uint32_t extents_length;
    struct oofs_extent extents_extents[OOFS_HDR_EXTENTS];
    uint32_t catalog_length;
    struct oofs_extent catalog_extents[OOFS_HDR_EXTENTS];
    uint8_t  name_length;
    uint8_t  name[OOFS_VOLNAME_MAX];
    uint8_t  reserved_ok;   /* decode's finding: 1 if the reserved bytes 0x110-0x1FB were 0 (not on disk) */
};

/* Decode 512 bytes into h. OOFS_ENOTOOFS without the magic, OOFS_EVERSION for another version, OOFS_ECORRUPT for
 * a bad CRC; else 0 (the fields still unchecked: oofs_hdr_check). */
int  oofs_hdr_decode(const uint8_t *buf, struct oofs_hdr *h);
/* Encode h into 512 bytes, with its copy field and the CRC. */
void oofs_hdr_encode(const struct oofs_hdr *h, uint8_t *buf);
/* The mount checks of format.md, but magic, version and CRC (decode's): 0 or OOFS_ECORRUPT. device_sectors, if not
 * 0, also bounds the volume. why, if not 0, gets a short reason. */
int  oofs_hdr_check(const struct oofs_hdr *h, uint32_t device_sectors, const char **why);

/* The blocks that hold bytes 0-1535: 3 at B = 512, 2 at 1 KiB, 1 from 2 KiB. */
uint32_t oofs_head_blocks(uint8_t block_shift);
/* The sector of the alternate header of a volume of total_blocks blocks. */
uint32_t oofs_alt_sector(uint32_t total_blocks, uint8_t block_shift);

/* ---- A B-tree, as the context keeps it: its header record, decoded (spec/format.md, "The header node") ---- */
struct oofs_tree {
    uint32_t root, first_leaf, last_leaf, records, nodes, free_nodes;
    uint16_t depth;
    uint8_t  tree;                  /* OOFS_TREE_CATALOG or OOFS_TREE_EXTENTS */
    uint8_t  dirty;                 /* the header record needs writing */
};

/* A B-tree walk's path: at each height (index 0 the leaves), the node, the record taken, and the node's
 * neighbours under the same parent (0 none). */
struct oofs_path {
    uint32_t node, left, right;
    uint16_t idx;
};

/* ---- The context: the caller's, with every buffer the library uses ---- */
struct oofs {
    /* set by the caller before use */
    const struct oofs_dev *dev;
    oofs_clock_fn clock;
    void         *clock_user;
    uint8_t       writer[4];        /* this driver's code for the header's writer field, e.g. "OOFL" */
    uint8_t      *node;             /* the first node buffer, node_size bytes */
    uint8_t      *node2;            /* the second, right after it */
    uint16_t      node_size;        /* each buffer's size (OOFS_NODE_MAX covers every volume) */

    /* the library's */
    struct oofs_hdr hdr;            /* the volume's header, as mounted */
    uint8_t  sec[OOFS_SECTOR];      /* the header's and general sector buffer */
    uint8_t  bm[OOFS_SECTOR];       /* the bitmap's one cached sector */
    uint32_t bm_lba;                /* its LBA; 0 none */
    uint8_t  bm_dirty;
    uint8_t  mounted;               /* 0 no, 1 read-only, 2 read-write */
    uint8_t  hdr_dirty;
    uint8_t  was_unclean;           /* the volume wasn't CLEAN when mounted */
    uint32_t bm_hint;               /* where the next allocation's search starts */
    uint8_t  mflags;                /* the mount's flags (OOFS_MOUNT_NOATIME) */

    /* F2: the trees, a walk's path, and the record and key buffers */
    struct oofs_tree cat, ext;
    struct oofs_path path[OOFS_MAX_DEPTH];
    uint8_t  below;                 /* the last descent met a key under an index node's first */
    uint16_t rec_len;
    uint8_t  rec[OOFS_REC_MAX];     /* the B-tree's record in hand: the one inserted, or a separator going up */
    uint8_t  crec[OOFS_REC_MAX];    /* the catalog's: the record it builds */
    uint8_t  key[OOFS_KEY_MAX + 2]; /* a key searched for */

    /* F3: streams. The extents tree is searched a sector at a time through xsec, so that finding a stream's
     * overflow extents needs no node buffer (the catalog's own are found in the middle of a catalog change). */
    uint8_t  xsec[OOFS_SECTOR];     /* a sector of the extents tree */
    uint32_t xsec_lba;              /* its LBA; 0 none (any write over it forgets it) */
    uint8_t  xrec[OOFS_EXT_REC];    /* an overflow record being built */
    struct oofs_xcache {            /* the overflow record last found */
        uint32_t id, pos, blocks;
        uint8_t  fork, valid;
        struct oofs_extent e[OOFS_HDR_EXTENTS];
    } xc;
    struct oofs_extent slots[3];    /* the extents in the record of the stream in hand */

    /* fsck's ownership map (optional): a bit a block, marked from every owner and compared with the bitmap, a
     * window of chk_map_size * 8 blocks at a time. Without one, fsck uses the second node buffer. */
    uint8_t *chk_map;
    uint32_t chk_map_size;

    /* F6: the intent log (log.c; format.md, "The intent log"). A change's writes to anything but a stream's bytes
     * go to the log, not their places; a read finds the latest copy there. Sectors 1 to log_done - 1 hold the
     * transactions committed; the open one's descriptor is at log_done and its sectors from log_done + log_desc
     * to log_end - 1. log_map gives each log sector's home (0 for the header and descriptors). log_index has bit
     * (home mod 512) set for every home put in log_map since the log was last emptied (point 53): a sector whose
     * bit is clear isn't in the log, so most reads and writes skip the search of log_map. A bit is never cleared
     * until the log is emptied, so a set bit means only "search". Memory only: rebuilt by every mount's scan. */
    uint32_t log_lba;               /* the log's first sector */
    uint32_t log_gen, log_seq;      /* the generation in its header; the next transaction's sequence */
    uint32_t log_lo, log_hi;        /* the least and greatest home in log_map */
    uint32_t log_replayed;          /* transactions the last mount (or fsck) found in the log */
    uint16_t log_lim;               /* the log's sectors in use: at most OOFS_LOG_SLOTS; 0 for no log */
    uint16_t log_desc;              /* each transaction's descriptor sectors */
    uint16_t log_done, log_end;
    uint16_t tx_depth;              /* transactions open: a group's and its calls' */
    int16_t  tx_err;                /* the first error of a call inside a group */
    uint8_t  tx_full;               /* the open transaction outgrew the log */
    uint8_t  tx_freed;              /* it freed blocks, or shrank a stream */
    uint8_t  freed;                 /* a transaction committed since the last barrier freed blocks or shrank a stream */
    uint8_t  fresh;                 /* the open transaction wrote stream bytes it brings inside a length */
    uint8_t  direct;                /* the write in hand is a stream's bytes: to their place, not the log */
    uint8_t  tx_undone;             /* the last transaction closed was undone */
    uint8_t  log_index[OOFS_LOG_INDEX];
    uint32_t log_map[OOFS_LOG_SLOTS];

    /* What is remembered from one call to the next, so that a read of an open file, or a lookup in the folder last
     * looked in, doesn't read and check the catalog again. One rule (oofs_forget, dev.c): it is remembered only
     * between transactions, on a mounted volume. A transaction, which every change is, forgets it all as it begins and
     * as it ends, however it ends; so do a mount and any write outside a transaction. */
    uint8_t  remember;              /* 1 from a mount to its unmount */
    uint8_t  kept_next;             /* the kept[] next given */
    uint32_t held, held2;           /* the catalog's node that node, and node2, holds, checked; 0 none */
    struct oofs_kept {              /* files read: each one's stream, from its record */
        uint32_t id;                /* 0 none */
        uint32_t length, modified, accessed;
        uint32_t now;               /* the date the access date was last found good at */
        struct oofs_extent e[3];
        uint8_t  fork;
    } kept[OOFS_KEPT];
};

/* Fill ctx's caller fields and zero the rest. nodes is OOFS_NODE_BUFS buffers of node_size bytes, one after
 * another: a split needs the node and its new sibling at once, a merge the node and its neighbour. */
void oofs_init(struct oofs *v, const struct oofs_dev *dev, oofs_clock_fn clock, void *clock_user,
               uint8_t *nodes, uint16_t node_size);

/* Block I/O, in the volume's blocks */
int oofs_read_sectors(struct oofs *v, uint32_t lba, uint32_t count, void *buf);
int oofs_write_sectors(struct oofs *v, uint32_t lba, uint32_t count, const void *buf);
int oofs_barrier(struct oofs *v);
/* Write zeros over count sectors from lba, through the node buffer. */
int oofs_zero_sectors(struct oofs *v, uint32_t lba, uint32_t count);
/* The date now, or 0 when there is no clock. */
uint32_t oofs_now(struct oofs *v);

/* Header I/O: read the copy at lba into h (decode only), and write h as copy (0 primary, 1 alternate). */
int oofs_hdr_read(struct oofs *v, uint32_t lba, struct oofs_hdr *h);
int oofs_hdr_write(struct oofs *v, const struct oofs_hdr *h, uint8_t copy);
/* Find the alternate when the primary can't say where it is: the device's end rounded down to each B from 64 KiB to
 * 512 bytes, the first copy that decodes, checks, is copy 1 and ends there. 0 and h, or OOFS_ECORRUPT. */
int oofs_hdr_find_alt(struct oofs *v, struct oofs_hdr *h, uint32_t *lba);

/* ---- The bitmap (on the mounted volume, or during oofs_mkfs) ---- */
int oofs_bm_get(struct oofs *v, uint32_t block, uint8_t *used);
/* Allocate the first free run at or after hint (wrapping), at least min and at most max blocks long. */
int oofs_bm_alloc(struct oofs *v, uint32_t hint, uint32_t min, uint32_t max, uint32_t *start, uint32_t *got);
/* Free a run; every block in it must be in use (else OOFS_ECORRUPT, and nothing changes). */
int oofs_bm_free(struct oofs *v, uint32_t start, uint32_t count);
/* Mark a run in use; every block in it must be free (else OOFS_ECORRUPT, and nothing changes). */
int oofs_bm_mark(struct oofs *v, uint32_t start, uint32_t count);
/* Count the 0 bits of blocks 0 to total_blocks - 1. */
int oofs_bm_count_free(struct oofs *v, uint32_t *count);
/* Write the cached sector if it changed. */
int oofs_bm_flush(struct oofs *v);

/* ---- Making a volume ---- */
struct oofs_mkfs_opts {
    uint32_t total_blocks;      /* the volume's blocks */
    uint8_t  block_shift;       /* 9-16 */
    uint8_t  node_shift;        /* 11-13 */
    uint16_t log_nodes;         /* the intent log, in nodes: 0, or 16 up */
    uint8_t  name_length;       /* 1-63 */
    const uint8_t *name;        /* Latin-1, as typed */
};
/* The layout oofs_mkfs would make, in h, without writing: OOFS_ENOSPC if it doesn't fit, OOFS_EINVAL or
 * OOFS_ENAME for bad options. */
int oofs_mkfs_layout(const struct oofs_mkfs_opts *o, uint32_t created, struct oofs_hdr *h);
/* The log nodes mkfs.oofs chooses for a volume: 32, or 16, or 0 when the log would take over an eighth of it. */
uint16_t oofs_mkfs_default_log(uint32_t total_blocks, uint8_t block_shift, uint8_t node_shift);
/* Make the volume on v->dev. v must not be mounted; its node buffer must hold a node. */
int oofs_mkfs(struct oofs *v, const struct oofs_mkfs_opts *o);

/* ---- Mount and unmount ---- */
#define OOFS_MOUNT_RDONLY  0x01
#define OOFS_MOUNT_NOATIME 0x02     /* never write a file's access date (format.md, "Dates") */
/* Read the primary header and check it, and the trees' header nodes. Read-write: refused if LOCKED (OOFS_EROFS)
 * or DAMAGED (OOFS_EDAMAGED); replays the intent log's transactions (v->log_replayed of them), clears CLEAN and
 * writes the header. A volume that wasn't CLEAN gets its free count recounted. Read-only, the log's
 * transactions are read but not replayed: the volume is seen as they leave it, and nothing is written. */
int oofs_mount(struct oofs *v, uint8_t flags);
/* Sync, then write the log's transactions to their places and empty it, and last set CLEAN, writing the
 * alternate and then the primary. */
int oofs_unmount(struct oofs *v);
/* Make every call that has returned durable: a barrier after the log's last transaction. CLEAN is left as it is.
 *
 * The durability promise (F6; format.md, point 46), on a volume with an intent log:
 *   - every call that changes the volume is atomic: after a crash, the next mount (or fsck.oofs) finds the volume
 *     as it was before the call or after it, never between; a group of calls between oofs_begin and oofs_end is
 *     one such change;
 *   - the calls are kept in order: after a crash the volume holds the changes of the calls up to some point, each
 *     whole, and every call that returned before the last oofs_sync (or oofs_unmount) is among them. A call
 *     returns before its change is durable; a call that allocates blocks after others were freed, or that
 *     appends a stream's bytes, puts a barrier of its own before its change;
 *   - a stream's bytes written over bytes it already had are not in the log: after a crash they may hold the new
 *     bytes even when their call is lost, or a mix, sector by sector, for the call in flight. Appended bytes, the
 *     zeros of a gap and an attribute stream's new copy are written before the change that makes them part of
 *     the stream, so a crash never shows a stream bytes it wasn't given;
 *   - a change too large for the log fails with OOFS_ENOSPC and changes nothing.
 * A volume without a log (log_blocks 0) has none of this: fsck.oofs -y repairs what a crash leaves. */
int oofs_sync(struct oofs *v);
/* A group of calls made one transaction: atomic together, as a single call is. oofs_begin opens it; oofs_end
 * closes it with err, the group's result: 0 commits it, any other undoes every call in it and returns err (or the
 * first error of a call inside, if err is 0 but one failed). OOFS_EAGAIN: the group didn't fit what was left of
 * the log, which is now empty; nothing changed, and the group may be run again. Groups don't nest across
 * oofs_end: a call inside one only joins it. */
int oofs_begin(struct oofs *v);
int oofs_end(struct oofs *v, int err);

/* ---- The catalog (spec/format.md, "The catalog") ----
 *
 * Names are Latin-1 as typed, 1-255 characters (spec/order.md); the library folds them for the key and keeps the
 * case in the record. Each call needs the volume mounted; those that change it, mounted read-write. */
struct oofs_entry {
    uint32_t id, parent;
    uint16_t kind;                  /* OOFS_KIND_FOLDER or OOFS_KIND_FILE */
    uint16_t flags;
    uint8_t  type[4], creator[4];
    uint32_t created, modified, accessed;
    uint32_t attr_length;
    struct oofs_extent attr_extent;
    uint8_t  finder[32];
    uint32_t data_length;           /* a file's */
    struct oofs_extent data_extents[3];
    uint32_t entries, change;       /* a folder's */
    uint8_t  name_length;           /* 0 for the root */
    uint8_t  name[OOFS_NAME_MAX];   /* as typed */
};

/* The entry name in folder parent: OOFS_ENOENT if none, OOFS_ENAME for a name the rules refuse. */
int oofs_lookup(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len, struct oofs_entry *e);
/* The entry with this ID, through its thread: OOFS_ENOENT if none. */
int oofs_get(struct oofs *v, uint32_t id, struct oofs_entry *e);
/* A path from the root: components separated by '/', empty ones skipped, "." and ".." as Linux reads them.
 * OOFS_ENOTDIR when a component before the last is a file. */
int oofs_resolve(struct oofs *v, const uint8_t *path, uint16_t len, struct oofs_entry *e);
/* Make an empty file or folder name in folder parent; e (if not 0) gets it. OOFS_EEXIST if the name is taken in
 * any case, OOFS_ENOTDIR if parent is a file, OOFS_ENOSPC when IDs or space run out. */
int oofs_create(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len, uint16_t kind,
                struct oofs_entry *e);
/* Remove a file or an empty folder: OOFS_ENOTEMPTY if it has entries. Its streams' blocks and overflow records
 * are freed, after its record and thread are gone. */
int oofs_remove(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len);
/* Rename and move: OOFS_EEXIST if the new name is another entry's, OOFS_EINVAL if a folder would go inside
 * itself. A change of case alone is a rename. */
int oofs_rename(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len,
                uint32_t new_parent, const uint8_t *new_name, uint16_t new_len);
/* Change a record's metadata in place: the fields which names (OOFS_SET_*) taken from e, the rest kept. Flags:
 * OOFS_EINVAL for a reserved bit or BUNDLE on a file; dates: OOFS_ERANGE unless 0 or valid. A change to anything
 * but the access date moves the parent folder's change counter and the volume's (format.md, "Change counters");
 * a value already there changes nothing. The library doesn't refuse a LOCKED record's change here or elsewhere:
 * the driver above says what LOCKED forbids (format.md, point 38). */
#define OOFS_SET_FLAGS      0x01
#define OOFS_SET_CREATED    0x02
#define OOFS_SET_MODIFIED   0x04
#define OOFS_SET_ACCESSED   0x08
#define OOFS_SET_TYPE       0x10
#define OOFS_SET_CREATOR    0x20
#define OOFS_SET_FINDER     0x40
int oofs_set(struct oofs *v, uint32_t id, uint8_t which, const struct oofs_entry *e);
/* A folder's entries in name order: after 0 gives the first, after the last one given the next (e and after may
 * be the same). OOFS_ENOENT past the last. */
int oofs_readdir(struct oofs *v, uint32_t folder, const struct oofs_entry *after, struct oofs_entry *e);

/* ---- Files (spec/format.md, "Extents and streams") ----
 *
 * A file is opened by its ID into a handle the caller owns; nothing is allocated and there is nothing to close.
 * Each call finds the record by the ID (or remembers it, if nothing on the volume has changed since), so handles
 * never go stale: two handles to one file see each other's changes, and a rename or a move between calls changes
 * nothing for them. Offsets are the caller's, 32-bit: a
 * stream is at most 4 GiB - 1 bytes, and a write or truncate past that is OOFS_EFBIG. A stream has no holes: a
 * write past the end, or a truncate that grows, fills the gap with zeros on the volume. */
struct oofs_file {
    uint32_t id;
    uint32_t length;                /* the stream's length after the last call */
    uint8_t  fork;                  /* OOFS_FORK_DATA, or OOFS_FORK_ATTR */
};
/* A file's data: OOFS_ENOENT if no such ID, OOFS_EISDIR for a folder. */
int oofs_open(struct oofs *v, uint32_t id, struct oofs_file *f);
/* A stream of a file or folder: the data (a file's only) or the attribute stream, raw: its bytes are kept as
 * written, unchecked (fsck's tools and tests use it). The items go through oofs_attr_* below, which keep the
 * format's rules. */
int oofs_open_fork(struct oofs *v, uint32_t id, uint8_t fork, struct oofs_file *f);
/* Read up to len bytes at off into buf: *got the bytes read, 0 at or past the end. The access date follows the
 * relatime rule on a read-write mount without OOFS_MOUNT_NOATIME. */
int oofs_read(struct oofs *v, struct oofs_file *f, uint32_t off, void *buf, uint32_t len, uint32_t *got);
/* Write len bytes from buf at off: *done the bytes written. A full volume writes what fits (whole blocks) and
 * returns OOFS_ENOSPC, the file consistent at its new length. The modification date is set, ARCHIVED cleared,
 * and the parent folder's and the volume's change counters go up. */
int oofs_write(struct oofs *v, struct oofs_file *f, uint32_t off, const void *buf, uint32_t len, uint32_t *done);
/* Set the length: shrinking frees blocks and overflow records, growing fills with zeros. OOFS_ENOSPC leaves the
 * file as it was. */
int oofs_truncate(struct oofs *v, struct oofs_file *f, uint32_t length);

/* ---- The attribute stream's items (spec/format.md, "The attribute stream"; F5) ----
 *
 * A file's or folder's attribute stream holds tagged items, unique and in ascending order of their tags' bytes.
 * A tag is four bytes, each $20-$7E, the first not a space. Every call reads the whole stream's item headers and
 * refuses one that breaks the format's rules (OOFS_ECORRUPT): fsck.oofs reports it. A set or a remove rewrites
 * the stream in place, moving the items after the one it changes; it is all or nothing when the volume is full
 * (OOFS_ENOSPC). Removing the last item frees the stream: an empty stream is no stream. A change sets no
 * modification date (that is the data's) but clears ARCHIVED and moves the parent folder's and the volume's change
 * counters (point 37); removing ICON clears CUSTOM_ICON (point 43). The library refuses nothing for LOCKED (point
 * 38). */
#define OOFS_ATTR_MAX       65536UL     /* an item's longest value, in bytes: Linux's XATTR_SIZE_MAX (point 40) */
#define OOFS_ATTR_ITEMS_MAX 65535u      /* items in a stream at most: its u16 count */
#define OOFS_ATTR_HDR       8           /* the stream's header, and each item's: its tag and length */
/* 1 if tag (4 bytes) is a valid tag. */
int oofs_attr_tag_ok(const uint8_t *tag);
/* The value of item tag of id: *len its length; its bytes in buf unless buf is 0. OOFS_ENOENT if there is no such
 * item, OOFS_ERANGE (with *len) if cap is smaller than the value, OOFS_EINVAL for a bad tag. */
int oofs_attr_get(struct oofs *v, uint32_t id, const uint8_t *tag, void *buf, uint32_t cap, uint32_t *len);
/* The item after tag after (0: the first): its tag in tag and its value's length in *len. OOFS_ENOENT past the
 * last. */
int oofs_attr_next(struct oofs *v, uint32_t id, const uint8_t *after, uint8_t *tag, uint32_t *len);
/* Set item tag to len bytes from buf, adding it or replacing its value. OOFS_EFBIG over OOFS_ATTR_MAX bytes (or
 * a stream past 4 GiB - 1), OOFS_ENOSPC for a full volume or a 65,536th item, OOFS_EINVAL for a bad tag. */
int oofs_attr_set(struct oofs *v, uint32_t id, const uint8_t *tag, const void *buf, uint32_t len);
/* Remove item tag: OOFS_ENOENT if there is none. */
int oofs_attr_remove(struct oofs *v, uint32_t id, const uint8_t *tag);
/* The checks every call makes, on bytes in memory (F7: an OO-Single file carries a stream): the stream's 8-byte
 * header, for a stream of length bytes: OOFS_ECORRUPT unless "OOAT", version 0 and room for an item; *count the
 * items it counts. And an item's 8-byte header at pos: OOFS_ECORRUPT unless its tag is valid and above prev's
 * (prev 0 for the first), its value within OOFS_ATTR_MAX, and the item, with its pad, inside the stream; *len the
 * value's length. */
int oofs_attr_hdr_check(const uint8_t *b, uint32_t length, uint16_t *count);
int oofs_attr_item_check(const uint8_t *b, const uint8_t *prev, uint32_t pos, uint32_t length, uint32_t *len);

/* ---- Types and creators (spec/registry.md; points 17 and 42; F5) ----
 *
 * The registry's extension table (spec/registry.txt, generated into oofs_registry.h) gives a type, and a creator
 * where it names one, to a file that arrives without a type; nothing else is BINA. These are helpers a driver
 * chooses to call: the library's create and rename set no type themselves. */
/* 1 if code (4 bytes) means none: four 0 bytes or four spaces. */
int oofs_code_none(const uint8_t *code);
/* The type (and creator, four 0 bytes if none) that name's extension gives: 1 if the table has its extension,
 * else 0 with BINA. The extension is what follows the name's last '.', not its first character, 1-8 ASCII letters
 * and digits, in any case. */
int oofs_type_by_ext(const uint8_t *name, uint16_t len, uint8_t *type, uint8_t *creator);
/* A file that arrived without a type gets its name's: id's type, if none, set by oofs_type_by_ext (its creator
 * too, if it has none and the table names one). A folder, or a file with a type, is left as it is. */
int oofs_type_arrived(struct oofs *v, uint32_t id);
/* After id was renamed from old_name: a file whose type is still the one old_name's extension gave (BINA for
 * none), and with no creator, gets its new name's (point 42). Anything else is left as it is. */
int oofs_type_renamed(struct oofs *v, uint32_t id, const uint8_t *old_name, uint16_t old_len);

/* ---- Checking (fsck.oofs) ---- */
#define OOFS_CHK_REPAIR 0x01          /* repair what is safe (format.md, point 35); CLEAN once the volume is whole */

enum oofs_chk_level { OOFS_CHK_INFO = 0, OOFS_CHK_ERROR = 1, OOFS_CHK_FIXED = 2 };
/* Each finding: a level and a line of text, a printf format holding up to two %lu, for a and b. */
typedef void (*oofs_report_fn)(void *user, int level, const char *fmt, uint32_t a, uint32_t b);

struct oofs_check_result {
    uint32_t errors;            /* found and left */
    uint32_t fixed;             /* found and repaired */
    uint8_t  used_alternate;    /* the primary failed; the alternate was read */
};
/* Check the volume on v->dev (not mounted). Returns 0 when it ran (the findings in r), or an error that stopped it
 * (OOFS_EIO; OOFS_EVERSION when the only header is another version's). With OOFS_CHK_REPAIR, a volume found
 * without errors gets CLEAN, loses DAMAGED, and has checked set (point 24). */
int oofs_check(struct oofs *v, uint8_t flags, oofs_report_fn report, void *report_user,
               struct oofs_check_result *r);

/* ---- OO-Single, the transfer format (spec/single.md; F7) ----
 *
 * A file or folder packed as one file: its data, then its metadata, then a 32-byte footer at the very end. A
 * folder's data is its entries' OO-Single files, one after another. These are the format's pieces, on bytes in
 * memory: the walk over a volume and the host's files is the tool's (cmd/osg.c). */
#define OOFS_OSG_FOOTER     32      /* the footer's bytes */
#define OOFS_OSG_VERSION    0       /* the OO-Single version this library reads and writes, and no other */
#define OOFS_OSG_FIXED      60      /* the metadata's fixed bytes, before the name */
#define OOFS_OSG_NAME_MAX   510     /* a name's bytes at most: 255 Latin-1 characters as UTF-8 */

#define OOFS_OSG_INNER      0x0001  /* the footer's flags: an entry inside a folder's OO-Single file */

struct oofs_osg_footer {
    uint16_t version;
    uint16_t flags;                 /* OOFS_OSG_INNER, or 0 for a file's top */
    uint32_t data_length, meta_length;
    uint32_t data_crc, meta_crc;    /* CRC-32C of the data and of the metadata */
};
/* Encode f into 32 bytes, with the magic and the footer's own CRC-32C. */
void oofs_osg_footer_encode(const struct oofs_osg_footer *f, uint8_t *buf);
/* Decode 32 bytes: OOFS_ENOTOOFS without the magic; OOFS_EVERSION for another version (f->version says which);
 * OOFS_ECORRUPT for a bad CRC, a flag or reserved byte not 0, or metadata shorter than its fixed bytes; else 0. The
 * lengths are the caller's to hold against what it has: data + metadata + 32 bytes, exactly. */
int  oofs_osg_footer_decode(const uint8_t *buf, struct oofs_osg_footer *f);

struct oofs_osg_meta {
    uint16_t kind;                  /* OOFS_KIND_FOLDER or OOFS_KIND_FILE */
    uint16_t flags;
    uint8_t  type[4], creator[4];
    uint32_t created, modified;
    uint8_t  finder[32];
    uint16_t name_length;           /* the name's bytes (UTF-8), after the fixed bytes */
    uint32_t attr_length;           /* the attribute stream's bytes, after the name and its pad; 0 none */
};
/* The metadata's bytes for a name of n bytes and an attribute stream of a bytes: 0 if past a u32. */
uint32_t oofs_osg_meta_size(uint16_t n, uint32_t a);
/* Encode m's fixed bytes (60). */
void oofs_osg_meta_encode(const struct oofs_osg_meta *m, uint8_t *buf);
/* Decode the fixed bytes of metadata meta_length bytes long: OOFS_ECORRUPT unless the kind is a file's or a
 * folder's, the flags known (BUNDLE a folder's only), the dates 0 or valid, the reserved bytes 0, the name 1 to
 * OOFS_OSG_NAME_MAX bytes, and the fixed bytes, the name, its pad and the attribute stream (none, or at least its
 * header and an item) exactly meta_length. The name's bytes, its pad and the stream are the caller's to check. */
int  oofs_osg_meta_decode(const uint8_t *buf, uint32_t meta_length, struct oofs_osg_meta *m);

/* ---- The manifest: a bundle's INFO (spec/single.md, "The manifest"; F7) ----
 *
 * Plain text, a key and its value a line. The parser walks the caller's bytes and allocates nothing; each line is
 * at most OOFS_MF_LINE bytes and its value at most OOFS_MF_WORDS words, so an entry fits a fixed struct. */
#define OOFS_MF_LINE        255     /* a line's bytes at most, its end (LF or CR LF) not counted */
#define OOFS_MF_WORDS       16      /* a value's words at most */
#define OOFS_MF_KEY         15      /* a key's characters at most */

/* The keys the format names (oofs_mf_entry.key_id) */
enum oofs_mf_key {
    OOFS_MK_OTHER = 0,              /* a key the format doesn't name: kept for a later version, ignored */
    OOFS_MK_NAME, OOFS_MK_CREATOR, OOFS_MK_VERSION, OOFS_MK_REQUIRES, OOFS_MK_DOCTYPE, OOFS_MK_OPENWITH,
    OOFS_MK_PREVIEW, OOFS_MK_TRANSLATE, OOFS_MK_COMMAND
};
/* What is wrong with a line (oofs_mf_entry.bad) */
enum oofs_mf_bad {
    OOFS_MB_NONE = 0,
    OOFS_MB_LONG,                   /* over OOFS_MF_LINE bytes */
    OOFS_MB_CHAR,                   /* a control character (but a tab), or DEL */
    OOFS_MB_KEY,                    /* no key: A-Z, then A-Z, 0-9 or _, at most OOFS_MF_KEY in all */
    OOFS_MB_EQUALS,                 /* no '=' after the key */
    OOFS_MB_EMPTY,                  /* nothing after the '=' */
    OOFS_MB_WORDS                   /* over OOFS_MF_WORDS words */
};

struct oofs_mf {                    /* the parser's place: the caller's */
    const uint8_t *p;
    uint32_t len, pos, line;
};
struct oofs_mf_entry {
    uint32_t line;                  /* its line number, from 1 */
    uint8_t  key_id;                /* enum oofs_mf_key */
    uint8_t  bad;                   /* enum oofs_mf_bad, when oofs_mf_next returned OOFS_ECORRUPT */
    uint8_t  key_len;
    uint8_t  value_len;             /* the value: after the '=', up to a ';' or the line's end, spaces trimmed */
    const uint8_t *key, *value;
    uint8_t  words;                 /* the value's words, separated by spaces and tabs */
    uint8_t  woff[OOFS_MF_WORDS], wlen[OOFS_MF_WORDS];     /* each word's offset in the value, and length */
};
void oofs_mf_init(struct oofs_mf *m, const uint8_t *buf, uint32_t len);
/* The next entry: 1 and e, or 0 at the end, or OOFS_ECORRUPT for a line that isn't one (e->line and e->bad say
 * which and why; the parser goes on past it). Blank lines and comments (';' to the line's end) are skipped. */
int oofs_mf_next(struct oofs_mf *m, struct oofs_mf_entry *e);
/* A word as a type, creator or class code: 1-4 characters, $21-$7E, padded with spaces. 0, or OOFS_EINVAL. */
int oofs_mf_code(const uint8_t *w, uint8_t n, uint8_t *code);
/* A word "name=value": 1 and the value (which may be empty) if the word starts with name and '=', else 0. */
int oofs_mf_pair(const uint8_t *w, uint8_t n, const char *name, const uint8_t **val, uint8_t *vlen);

#endif
