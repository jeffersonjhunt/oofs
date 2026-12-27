/* fuzz.c: a mutation fuzzer of our own for mount, the catalog's walk and fsck (gcc has no libFuzzer, and AFL++
 * isn't installed here; the design asks for one or the other, and this does their job for these targets).
 *
 * Seed volumes are made in memory with the library: 2, 4 and 8 KiB nodes, block sizes from 512 bytes to 4 KiB,
 * catalogs of nested folders and files with names short and long (a deep tree at 2 KiB), an empty volume, and
 * files with data, some fragmented into the extents tree (two seeds hold overflow records, one of them with a
 * catalog grown past the header's 8 extents), and (F5) attribute streams of a few items, the root's among them,
 * one with CUSTOM_ICON and some grown into the extents tree. Each iteration takes a seed, damages it (bits, bytes,
 * 16- and 32-bit fields set to telling values, block numbers near the volume's, runs copied or zeroed), mostly in
 * the catalog's nodes (where the records' extents are), the rest in the extents tree (the overflow records), the
 * headers (their CRC usually made good again, so the damage reaches what is behind them), the bitmap and the
 * attribute streams' first blocks, then:
 *
 *   - fsck without repairs (oofs_check);
 *   - mount read-only, and walk everything: readdir of every folder reached, each entry by ID, by name and by path,
 *     each file's bytes read, and each entry's items listed and read;
 *   - mount read-write, a few creates, renames and removes, writes, reads and truncates, items set and removed,
 *     unmount, fsck;
 *   - fsck with repairs, and fsck again.
 *
 * A bad volume must be refused or reported, never crash (run it in the sanitizer build) or hang (a 10-second alarm
 * an iteration). And where the first fsck finds nothing wrong, the library must keep it so: no call may fail with
 * OOFS_ECORRUPT or OOFS_EIO, and fsck after the changes must find it clean.
 *
 * F7: every fourth iteration unpacks a damaged OO-Single file instead (oofs's unpack, cmd/osg.c). Three are packed
 * from the seeds (a whole volume of folders and items, one with files of data, and a folder), then damaged (bits,
 * bytes, the footers' and metadata's fields set to telling values, the file cut short or grown, runs copied or
 * zeroed), and mostly given good CRCs again, every entry's, so that the damage reaches the walk behind them. Each
 * is unpacked into a folder of a clean volume: it must be refused with a reason or unpack whole, never crash or
 * hang, never change anything outside that folder (the root's entries as they were, the folder holding nothing
 * after a refusal and one entry after an unpack), and leave the volume clean to fsck.
 *
 *   fuzz [-s seed] [-i iterations] [-t seconds] [-x iteration] [-v]
 *
 * -x runs one iteration and writes its damaged image to fuzz-<iteration>.img (or its OO-Single file to
 * fuzz-<iteration>.oos), to reproduce a finding. */
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "oofs.h"
#include "oofs_int.h"
#include "oofs_host.h"
#include "tool.h"

#define NSEEDS      8
#define MAXREG      24

struct region { uint32_t off, len; };       /* bytes of the image */

struct seed {
    uint32_t sectors;
    uint8_t *img;
    struct region cat[MAXREG], ext[MAXREG], other[4], attr[MAXREG];
    int ncat, next, nother, nattr;
    uint16_t N;
    uint8_t  bs9;               /* block_shift - 9 */
    uint32_t cat_nodes;
};

static struct seed seeds[NSEEDS];
static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 10, 0, 0 } };
static struct oofs_ramdev ram;
static struct oofs v;
static uint64_t rng;
static unsigned long iter, findings, n_clean, n_ro, n_rw, n_fixed, n_osg, n_osg_ok;
static volatile sig_atomic_t alarm_iter;
static int verbose;

/* One draw to a call or an assignment, the others first into variables: the order in which C evaluates a call's
 * arguments, or an assignment's two sides, is the compiler's (gcc's differs between x86_64 and arm64), and a seed
 * must give one sequence everywhere. */
static uint32_t rnd(uint32_t n)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return n ? (uint32_t)((rng * 2685821657736338717ULL) >> 33) % n : 0;
}

static void on_alarm(int sig)
{
    static const char msg[] = "fuzz: an iteration hung (over 10 s)\n";
    (void)sig;
    if (write(2, msg, sizeof msg - 1) < 0)
        _exit(3);
    _exit(3);
}

static void finding(const char *what, long a)
{
    findings++;
    fprintf(stderr, "fuzz: iteration %lu: %s (%ld)\n", iter, what, a);
}

/* ---- the seeds ---- */

static uint16_t mkname(uint8_t *b, uint32_t i, uint16_t len)
{
    static const char alpha[] = "abcXYZ .-_019\xE9\xC9";     /* a long name keeps to ASCII, to fit as UTF-8 */
    uint16_t k, span = len > 100 ? 13 : sizeof alpha - 1;

    for (k = 0; k < len; k++)
        b[k] = (uint8_t)alpha[(k * 7 + i * 3) % span];
    for (k = 0; k < 4 && k < len; k++) {
        b[len - 1 - k] = (uint8_t)('0' + i % 10);
        i /= 10;
    }
    return len;
}

static void regions(struct seed *s, const struct oofs_extent *e, uint8_t bs, struct region *r, int *n)
{
    int i;

    for (i = 0; i < OOFS_HDR_EXTENTS && e[i].count && *n < MAXREG; i++) {
        r[*n].off = e[i].start << bs;
        r[*n].len = e[i].count << bs;
        (*n)++;
    }
    (void)s;
}

static uint8_t data[70000];

/* Files with data: nfiles of them in the root, written in turns of a block or so, so that each is fragmented
 * (past 3 extents, into the extents tree) when frag is set, else written whole. */
static void add_files(int nfiles, int frag)
{
    struct oofs_entry e;
    struct oofs_file f;
    uint8_t name[16];
    uint32_t ids[8], done, B = 1UL << v.hdr.block_shift;
    int i, k;

    for (i = 0; i < nfiles && i < 8; i++) {
        memcpy(name, "data-0", 6);
        name[5] = (uint8_t)('0' + i);
        if (oofs_create(&v, OOFS_ID_ROOT, name, 6, OOFS_KIND_FILE, &e))
            abort();
        ids[i] = e.id;
    }
    for (k = 0; k < (frag ? 14 : 1); k++)
        for (i = 0; i < nfiles && i < 8; i++)
            if (oofs_open(&v, ids[i], &f) || oofs_write(&v, &f, f.length, data, frag ? B : 3000 + 977 * (uint32_t)i,
                                                        &done))
                abort();
}

static const char *const TAGS[5] = { "CMNT", "ICON", "PREV", "app1", "zz z" };

/* Attribute streams: items on the root and on every fifth entry (ICON with CUSTOM_ICON on one), and, with frag,
 * one stream grown in turns with a file's data, so that it reaches the extents tree. */
static void add_attrs(int frag)
{
    struct oofs_entry e, pad;
    uint32_t id, done, k;
    struct oofs_file f;

    for (id = OOFS_ID_ROOT; id < v.hdr.next_id; id = id == OOFS_ID_ROOT ? OOFS_FIRST_ID : id + 5) {
        if (oofs_get(&v, id, &e))
            continue;
        for (k = 0; k < 1 + id % 3; k++)
            if (oofs_attr_set(&v, id, (const uint8_t *)TAGS[(id + k) % 5], data, 3 + 97 * k + id % 50))
                abort();
        if (id % 7 == 2 && !oofs_attr_get(&v, id, (const uint8_t *)"ICON", 0, 0, &done)) {
            e.flags = OOFS_FL_CUSTOM_ICON;
            if (oofs_set(&v, id, OOFS_SET_FLAGS, &e))
                abort();
        }
    }
    if (!frag)
        return;
    if (oofs_create(&v, OOFS_ID_ROOT, (const uint8_t *)"attrs", 5, OOFS_KIND_FILE, &e)
        || oofs_create(&v, OOFS_ID_ROOT, (const uint8_t *)"apad", 4, OOFS_KIND_FILE, &pad))
        abort();
    for (k = 0; k < 12; k++) {
        char tag[16];
        snprintf(tag, sizeof tag, "T%03u", (unsigned)k);
        if (oofs_attr_set(&v, e.id, (const uint8_t *)tag, data, 1000)
            || oofs_open(&v, pad.id, &f) || oofs_write(&v, &f, f.length, data, 1000, &done))
            abort();
    }
}

/* The attribute streams' first extents, as regions to damage. */
static void attr_regions(struct seed *s, uint8_t bs)
{
    struct oofs_entry e;
    uint32_t id;

    s->nattr = 0;
    for (id = OOFS_ID_ROOT; id < v.hdr.next_id && s->nattr < MAXREG; id = id == OOFS_ID_ROOT ? OOFS_FIRST_ID : id + 1)
        if (!oofs_get(&v, id, &e) && e.attr_length) {
            s->attr[s->nattr].off = e.attr_extent.start << bs;
            s->attr[s->nattr].len = e.attr_extent.count << bs;
            s->nattr++;
        }
}

static void make_seed(struct seed *s, uint32_t sectors, uint8_t bs, uint8_t ns, int entries, int longnames,
                      int files)
{
    struct oofs_mkfs_opts o;
    struct oofs_entry e;
    uint8_t name[255];
    uint32_t folders[16], nf = 1;
    int i;

    memset(ram.data, 0, (size_t)8192 * 512);
    ram.dev.sectors = sectors;
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = sectors >> (bs - 9);
    o.block_shift = bs;
    o.node_shift = ns;
    o.name = (const uint8_t *)"Fuzz";
    o.name_length = 4;
    if (oofs_mkfs(&v, &o) || oofs_mount(&v, 0))
        abort();
    folders[0] = OOFS_ID_ROOT;
    for (i = 0; i < entries; i++) {
        uint16_t len = (uint16_t)(longnames && i % 3 == 0 ? 200 + i % 56 : 1 + i % 12);
        uint16_t kind = i % 4 == 0 ? OOFS_KIND_FOLDER : OOFS_KIND_FILE;
        if (oofs_create(&v, folders[(uint32_t)i % nf], name, mkname(name, (uint32_t)i, len), kind, &e))
            abort();
        if (kind == OOFS_KIND_FOLDER && nf < 16)
            folders[nf++] = e.id;
    }
    if (files)
        add_files(files > 0 ? files : -files, files < 0);
    add_attrs(files < 0);
    attr_regions(s, bs);
    if (oofs_unmount(&v))
        abort();
    s->sectors = sectors;
    s->bs9 = (uint8_t)(bs - 9);
    s->N = (uint16_t)(1u << ns);
    s->cat_nodes = v.cat.nodes;
    s->img = malloc((size_t)sectors * 512);
    if (!s->img)
        abort();
    memcpy(s->img, ram.data, (size_t)sectors * 512);
    regions(s, v.hdr.catalog_extents, bs, s->cat, &s->ncat);
    regions(s, v.hdr.extents_extents, bs, s->ext, &s->next);
    s->other[0].off = 1024;                                  /* the primary header */
    s->other[0].len = 512;
    s->other[1].off = sectors * 512 - 512;                   /* the alternate */
    s->other[1].len = 512;
    s->other[2].off = v.hdr.bitmap_start << bs;              /* the bitmap */
    s->other[2].len = v.hdr.bitmap_blocks << bs;
    s->nother = 3;
}

/* A 1 KiB-block volume of 2 KiB nodes whose catalog grew past the header's 8 extents into the extents tree: a
 * fragmented file written between the catalog's growths keeps them apart. */
static void make_catalog_seed(struct seed *s)
{
    uint8_t name[255];
    uint32_t i;
    struct oofs_entry e;
    struct oofs_file f;
    uint32_t done;

    make_seed(s, 8192, 10, 11, 0, 0, 0);
    free(s->img);
    ram.dev.sectors = 8192;
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    if (oofs_mount(&v, 0) || oofs_create(&v, OOFS_ID_ROOT, (const uint8_t *)"filler", 6, OOFS_KIND_FILE, &e))
        abort();
    for (i = 0; i < 2000; i++) {
        uint32_t pos;
        struct oofs_extent x[8];
        if (oofs_ext_floor(&v, OOFS_ID_CATALOG, 0, OOFS_POS_LAST, &pos, x) == OOFS_OK && x[2].count)
            break;                      /* the catalog's third extent past the header's 8 */
        if (oofs_open(&v, e.id, &f) || oofs_write(&v, &f, f.length, data, 1024, &done))
            abort();
        if (oofs_create(&v, OOFS_ID_ROOT, name, mkname(name, i, 120), i % 5 ? OOFS_KIND_FILE : OOFS_KIND_FOLDER, 0))
            abort();
    }
    if (i == 2000 || oofs_unmount(&v))
        abort();
    s->cat_nodes = v.cat.nodes;
    s->img = malloc((size_t)8192 * 512);
    if (!s->img)
        abort();
    memcpy(s->img, ram.data, (size_t)8192 * 512);
    s->ncat = s->next = 0;
    regions(s, v.hdr.catalog_extents, 10, s->cat, &s->ncat);
    regions(s, v.hdr.extents_extents, 10, s->ext, &s->next);
}

/* ---- damage ---- */

static uint32_t pick(const struct region *r, int n)
{
    uint32_t total = 0, x;
    int i;

    for (i = 0; i < n; i++)
        total += r[i].len;
    x = rnd(total);
    for (i = 0; i < n; i++) {
        if (x < r[i].len)
            return r[i].off + x;
        x -= r[i].len;
    }
    return r[0].off;
}

static void mutate(const struct seed *s, uint8_t *img)
{
    static const uint32_t u32s[] = { 0, 1, 2, 3, 4, 15, 16, 17, 0x7FFFFFFFUL, 0xFFFFFFFFUL, 0x80000000UL, 0 };
    uint32_t where, size = s->sectors * 512, k = rnd(100), x, len;
    uint16_t u16s[] = { 0, 1, 2, 6, 16, 80, 0xFFFF, 0x8000, 0 };
    int region = (int)k;
    int header = 0;

    u16s[8] = (uint16_t)(s->N - 6);
    if (region < 56)
        where = pick(s->cat, s->ncat);
    else if (region < 65)
        where = pick(s->ext, s->next);
    else if (region < 74) {
        where = pick(&s->other[0], 1);
        header = 1;
    } else if (region < 78)
        where = pick(&s->other[1], 1);
    else if (region < 86)
        where = pick(&s->other[2], 1);
    else if (region < 96 && s->nattr)
        where = pick(s->attr, s->nattr);                    /* an attribute stream's items */
    else
        where = rnd(size);
    switch (rnd(8)) {
    case 0:
        img[where] ^= (uint8_t)(1u << rnd(8));
        break;
    case 1:
        img[where] = (uint8_t)rnd(256);
        break;
    case 2: {
        static const uint8_t u8s[] = { 0, 1, 2, 3, 4, 5, 0x7F, 0x80, 0x83, 0xFE, 0xFF };
        img[where] = u8s[rnd(sizeof u8s)];
        break;
    }
    case 3:
        where &= ~1u;
        if (where + 2 <= size)
            oofs_put16le(img + where, rnd(3) ? u16s[rnd(9)] : (uint16_t)rnd(s->N));
        break;
    case 4:
        where &= ~3u;
        if (where + 4 <= size) {
            uint32_t blocks = s->sectors >> s->bs9;
            switch (rnd(4)) {
            case 0: x = u32s[rnd(sizeof u32s / sizeof u32s[0] - 1)]; break;
            case 1: x = rnd(s->cat_nodes + 3); break;
            case 2: x = rnd(blocks + 2); break;                     /* a block number, near the volume's */
            default: x = oofs_get32le(img + where) + rnd(5) - 2; break;   /* a length or count nudged */
            }
            oofs_put32le(img + where, x);
        }
        break;
    case 5:                                                 /* a run copied from elsewhere in the catalog */
        len = 2 + rnd(62);
        x = pick(s->cat, s->ncat);
        if (where + len <= size && x + len <= size)
            memmove(img + where, img + x, len);
        break;
    case 6:                                                 /* a run zeroed */
        len = 1 + rnd(64);
        if (where + len <= size)
            memset(img + where, 0, len);
        break;
    default:                                                /* a node's count or a record's offset */
        where = where / s->N * s->N;
        if (where + s->N <= size && rnd(2))
            oofs_put16le(img + where + 10, (uint16_t)rnd(40));
        else if (where + s->N <= size) {
            x = rnd(12);                                    /* one draw at a time: see rnd() */
            oofs_put16le(img + where + s->N - 2 - 2 * x, (uint16_t)rnd(s->N));
        }
        break;
    }
    if (header && rnd(5)) {                                 /* the CRC made good, so the damage goes deeper */
        uint8_t *h = img + 1024;
        oofs_put32le(h + 0x1FC, oofs_crc32(0, h, 0x1FC));
    }
}

/* ---- the targets ---- */

static void read_file(uint32_t id)
{
    static uint8_t b[70000];
    struct oofs_file f;
    uint32_t got, off, len;

    if (oofs_open(&v, id, &f) == OOFS_OK) {
        off = rnd(2) ? 0 : rnd(f.length + 1);
        len = 1 + rnd(sizeof b - 1);
        oofs_read(&v, &f, off, b, len, &got);
    }
}

/* id's items, listed and each read. */
static void read_items(uint32_t id)
{
    static uint8_t b[OOFS_ATTR_MAX];
    uint8_t t[4], prev[4];
    uint32_t len, got;
    int n = 0;

    if (oofs_attr_next(&v, id, 0, t, &len))
        return;
    do {
        oofs_attr_get(&v, id, t, b, rnd(4) ? sizeof b : rnd(64), &got);
        memcpy(prev, t, 4);
    } while (++n < 100 && !oofs_attr_next(&v, id, prev, t, &len));
}

static void walk_all(void)
{
    static uint32_t stack[256];
    static uint8_t path[OOFS_NAME_MAX + 1];
    struct oofs_entry e, g;
    int sp = 0, visits = 0, err;
    uint32_t f;

    stack[sp++] = OOFS_ID_ROOT;
    while (sp > 0 && visits < 3000) {
        f = stack[--sp];
        err = oofs_readdir(&v, f, 0, &e);
        while (!err && visits++ < 3000) {
            oofs_get(&v, e.id, &g);
            oofs_lookup(&v, f, e.name, e.name_length, &g);
            path[0] = '/';
            memcpy(path + 1, e.name, e.name_length);
            oofs_resolve(&v, path, (uint16_t)(e.name_length + 1), &g);
            if (e.kind == OOFS_KIND_FILE)
                read_file(e.id);
            read_items(e.id);
            if (e.kind == OOFS_KIND_FOLDER && sp < 256)
                stack[sp++] = e.id;
            err = oofs_readdir(&v, f, &e, &e);
        }
    }
    oofs_resolve(&v, (const uint8_t *)"/a/../b/./c", 11, &g);
    read_items(OOFS_ID_ROOT);
}

static int changes(int strict)
{
    struct oofs_entry e;
    uint8_t name[255], other[255];
    int i, err, bad = 0;
    uint16_t n;

    for (i = 0; i < 10; i++) {
        struct oofs_file f;
        uint32_t done, off, len, to, id = rnd(2) ? 16 + rnd(40) : 16 + rnd(200);
        uint32_t at = 1000 + rnd(50);

        n = mkname(name, at, (uint16_t)(1 + rnd(rnd(4) ? 20 : 250)));
        if (rnd(5) == 0) {
            /* an item set or removed (on the root, now and then) */
            const uint8_t *tag = (const uint8_t *)TAGS[rnd(5)];
            if (rnd(8) == 0)
                id = OOFS_ID_ROOT;
            err = rnd(3) ? oofs_attr_set(&v, id, tag, data, rnd(rnd(4) ? 3000 : sizeof data))
                         : oofs_attr_remove(&v, id, tag);
            if (strict && (err == OOFS_ECORRUPT || err == OOFS_EIO)) {
                finding("an item's call failed on a volume fsck found clean", err);
                bad = 1;
            }
            continue;
        }
        if (rnd(2)) {
            /* a file's bytes: written, read, truncated */
            err = oofs_open(&v, id, &f);
            if (!err) {
                switch (rnd(4)) {
                case 0:
                    off = rnd(2) ? f.length : rnd(f.length + 9000);
                    len = rnd(sizeof data);
                    err = oofs_write(&v, &f, off, data, len, &done);
                    break;
                case 1:
                    err = oofs_truncate(&v, &f, rnd(2) ? rnd(f.length + 1) : f.length + rnd(20000));
                    break;
                default:
                    off = rnd(f.length + 1);
                    len = rnd(sizeof data);
                    err = oofs_read(&v, &f, off, data, len, &done);
                    break;
                }
            }
            if (strict && (err == OOFS_ECORRUPT || err == OOFS_EIO)) {
                finding("a file call failed on a volume fsck found clean", err);
                bad = 1;
            }
            continue;
        }
        switch (rnd(4)) {
        case 0:
        case 1:
            to = rnd(3) ? OOFS_ID_ROOT : 16 + rnd(20);
            err = oofs_create(&v, to, name, n, rnd(2) ? OOFS_KIND_FILE : OOFS_KIND_FOLDER, &e);
            break;
        case 2:
            to = rnd(2) ? OOFS_ID_ROOT : 16 + rnd(20);
            at = 2000 + rnd(50);
            len = 1 + rnd(30);
            err = oofs_rename(&v, OOFS_ID_ROOT, name, n, to, other, mkname(other, at, (uint16_t)len));
            break;
        default:
            err = oofs_remove(&v, rnd(2) ? OOFS_ID_ROOT : 16 + rnd(20), name, n);
            break;
        }
        if (strict && (err == OOFS_ECORRUPT || err == OOFS_EIO)) {
            finding("a call failed on a volume fsck found clean", err);
            bad = 1;
        }
    }
    return bad;
}

static void one(const struct seed *s, int dump)
{
    struct oofs_check_result r1, r2;
    int k, n = 1 + (int)rnd(rnd(4) ? 3 : 8), clean;

    ram.dev.sectors = s->sectors;
    memcpy(ram.data, s->img, (size_t)s->sectors * 512);
    for (k = 0; k < n; k++)
        mutate(s, ram.data);
    if (dump) {
        char fn[64];
        FILE *f;
        snprintf(fn, sizeof fn, "fuzz-%lu.img", iter);
        f = fopen(fn, "wb");
        if (f) {
            fwrite(ram.data, 512, s->sectors, f);
            fclose(f);
            fprintf(stderr, "fuzz: wrote %s\n", fn);
        }
    }
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);

    /* fsck, no repairs */
    if (oofs_check(&v, 0, 0, 0, &r1) != OOFS_OK)
        r1.errors = 1;
    clean = r1.errors == 0;
    n_clean += clean;

    /* mount read-only and walk */
    if (oofs_mount(&v, OOFS_MOUNT_RDONLY) == OOFS_OK) {
        n_ro++;
        walk_all();
        oofs_unmount(&v);
    } else if (clean) {
        finding("a volume fsck found clean doesn't mount", 0);
    }

    /* mount read-write and change it; fsck after */
    if (oofs_mount(&v, 0) == OOFS_OK) {
        n_rw++;
        changes(clean);
        if (oofs_unmount(&v) != OOFS_OK) {
            if (clean)
                finding("unmount failed on a volume fsck found clean", 0);
            v.mounted = 0;
        }
        if (oofs_check(&v, 0, 0, 0, &r2) == OOFS_OK && clean && r2.errors)
            finding("fsck finds errors after changes to a volume it found clean", (long)r2.errors);
    } else {
        v.mounted = 0;
    }

    /* fsck with repairs, then again */
    oofs_check(&v, OOFS_CHK_REPAIR, 0, 0, &r1);
    n_fixed += r1.fixed != 0;
    oofs_check(&v, 0, 0, 0, &r2);
    if (clean && r2.errors)
        finding("fsck -y left errors on a volume it found clean", (long)r2.errors);
}

/* ---- OO-Single files (F7) ---- */

struct blob {
    uint8_t *p;
    uint32_t len, cap;
};

static struct blob arch[3];
static uint8_t *timg;                   /* the clean volume an OO-Single file is unpacked onto */
#define TSEC 4096u

static int blob_put(void *user, const void *b, uint32_t n)
{
    struct blob *x = user;

    if (x->len + n > x->cap) {
        x->cap = (x->len + n) * 2;
        x->p = realloc(x->p, x->cap);
        if (!x->p)
            abort();
    }
    memcpy(x->p + x->len, b, n);
    x->len += n;
    return 0;
}

static int blob_get(void *user, uint64_t off, void *b, uint32_t n)
{
    struct blob *x = user;

    if (off > x->len || n > x->len - off)
        return OOFS_EIO;
    memcpy(b, x->p + off, n);
    return 0;
}

/* Pack entry id of seed s into a. */
static void pack_seed(const struct seed *s, uint32_t id, struct blob *a)
{
    struct oofs_entry e;
    struct osg_out out;
    char why[600];

    ram.dev.sectors = s->sectors;
    memcpy(ram.data, s->img, (size_t)s->sectors * 512);
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    out.put = blob_put;
    out.user = a;
    if (oofs_mount(&v, OOFS_MOUNT_RDONLY) || oofs_get(&v, id, &e) || osg_pack(&v, &e, &out, why, sizeof why))
        abort();
    oofs_unmount(&v);
}

static void make_osg_seeds(void)
{
    struct oofs_mkfs_opts o;
    struct oofs_entry e, f;

    pack_seed(&seeds[2], OOFS_ID_ROOT, &arch[0]);            /* folders, long names, items, CUSTOM_ICON */
    pack_seed(&seeds[5], OOFS_ID_ROOT, &arch[1]);            /* files of data */
    /* the first folder of the deep tree that holds something, with all in it */
    ram.dev.sectors = seeds[0].sectors;
    memcpy(ram.data, seeds[0].img, (size_t)seeds[0].sectors * 512);
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    if (oofs_mount(&v, OOFS_MOUNT_RDONLY))
        abort();
    e.id = 0;
    for (f.id = 0; oofs_readdir(&v, OOFS_ID_ROOT, f.id ? &f : 0, &f) == OOFS_OK; )
        if (f.kind == OOFS_KIND_FOLDER && f.entries) {
            e = f;
            break;
        }
    oofs_unmount(&v);
    if (e.id)
        pack_seed(&seeds[0], e.id, &arch[2]);
    if (!arch[2].len)
        abort();
    /* the target: a new 2 MiB volume of 2 KiB nodes, a folder to unpack into and a file beside it */
    memset(ram.data, 0, (size_t)TSEC * 512);
    ram.dev.sectors = TSEC;
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = TSEC >> 1;
    o.block_shift = 10;
    o.node_shift = 11;
    o.log_nodes = 16;
    o.name = (const uint8_t *)"Target";
    o.name_length = 6;
    if (oofs_mkfs(&v, &o) || oofs_mount(&v, 0)
        || oofs_create(&v, OOFS_ID_ROOT, (const uint8_t *)"target", 6, OOFS_KIND_FOLDER, &e)
        || oofs_create(&v, OOFS_ID_ROOT, (const uint8_t *)"keep.txt", 8, OOFS_KIND_FILE, &e) || oofs_unmount(&v))
        abort();
    timg = malloc((size_t)TSEC * 512);
    if (!timg)
        abort();
    memcpy(timg, ram.data, (size_t)TSEC * 512);
}

/* Make every CRC of the entry ending at end good again, its entries' first (a test's walk: recursion, bounded).
 * Where the entry begins, or end if it can't be walked. */
static uint32_t fix_crcs(uint8_t *b, uint32_t start, uint32_t end, int depth)
{
    uint32_t d, m, total, s, pos, ms;
    uint8_t *f;

    if (depth > TOOL_DEPTH + 4 || end - start < OOFS_OSG_FOOTER)
        return end;
    f = b + end - OOFS_OSG_FOOTER;
    if (memcmp(f, "OOSG", 4))
        return end;
    d = oofs_get32le(f + 8);
    m = oofs_get32le(f + 12);
    total = d + m + OOFS_OSG_FOOTER;
    if (d > end - start || m > end - start || total > end - start || total < d)
        return end;
    s = end - total;
    if (m >= OOFS_OSG_FIXED && oofs_get16le(b + s + d) == OOFS_KIND_FOLDER)
        for (pos = s + d; pos > s; pos = ms) {
            ms = fix_crcs(b, s, pos, depth + 1);
            if (ms == pos)
                break;
        }
    oofs_put32le(f + 16, oofs_crc32c(0, b + s, d));
    oofs_put32le(f + 20, oofs_crc32c(0, b + s + d, m));
    oofs_put32le(f + 28, oofs_crc32c(0, f, 28));
    return s;
}

static void mutate_osg(struct blob *a)
{
    static const uint32_t tell[] = { 0, 1, 2, 31, 32, 59, 60, 61, 0x7FFFFFFFUL, 0xFFFFFFFFUL, 0xFFFFFFE0UL };
    uint32_t off, n, k, hits[64], nh = 0;

    for (off = 0; off + 4 <= a->len && nh < 64; off++)
        if (!memcmp(a->p + off, "OOSG", 4))
            hits[nh++] = off;
    switch (rnd(9)) {
    case 0:
        if (a->len) {
            off = rnd(a->len);
            a->p[off] ^= (uint8_t)(1u << rnd(8));
        }
        break;
    case 1:
        if (a->len) {
            off = rnd(a->len);
            a->p[off] = (uint8_t)rnd(256);
        }
        break;
    case 2: case 3:                     /* a footer's field: version, flags, the lengths, the CRCs */
        if (nh && (off = hits[rnd(nh)]) + 32 <= a->len) {
            k = 4 + 2 * rnd(12);
            n = tell[rnd(sizeof tell / sizeof tell[0])];
            if (rnd(2))
                n = oofs_get32le(a->p + off + (k & ~3u)) + rnd(5) - 2;
            if (k < 8)
                oofs_put16le(a->p + off + k, (uint16_t)n);
            else
                oofs_put32le(a->p + off + (k & ~3u), n);
        }
        break;
    case 4:                             /* the metadata's fields: kind, flags, the dates, the name's length */
        if (nh && (off = hits[rnd(nh)]) + 32 <= a->len) {
            uint32_t m = oofs_get32le(a->p + off + 12);
            static const uint8_t at[] = { 0, 2, 12, 16, 52, 54, 56 };
            if (m >= OOFS_OSG_FIXED && m <= off) {
                k = at[rnd(sizeof at)];
                n = tell[rnd(sizeof tell / sizeof tell[0])];
                if (k == 12 || k == 16 || k == 56)
                    oofs_put32le(a->p + off - m + k, rnd(2) ? n : oofs_get32le(a->p + off - m + k) + rnd(5) - 2);
                else
                    oofs_put16le(a->p + off - m + k, (uint16_t)(rnd(2) ? n : oofs_get16le(a->p + off - m + k) + rnd(5) - 2));
            }
        }
        break;
    case 5:                             /* cut short */
        a->len = rnd(a->len + 1);
        break;
    case 6:                             /* grown */
        n = rnd(80);
        for (k = 0; k < n; k++) {
            uint8_t c = (uint8_t)rnd(256);
            blob_put(a, &c, 1);
        }
        break;
    case 7: case 8:                     /* a run copied, or zeroed */
        if (a->len > 2) {
            uint32_t from = rnd(a->len), to = rnd(a->len), len = 1 + rnd(200);
            if (from + len > a->len)
                len = a->len - from;
            if (to + len > a->len)
                len = a->len - to;
            if (rnd(2))
                memmove(a->p + to, a->p + from, len);
            else
                memset(a->p + to, 0, len);
        }
        break;
    }
}

static uint32_t root_census(uint32_t *ids, uint32_t *target, uint32_t *in_target)
{
    struct oofs_entry e;
    uint32_t n = 0;

    *target = 0;
    for (e.id = 0; oofs_readdir(&v, OOFS_ID_ROOT, e.id ? &e : 0, &e) == OOFS_OK; ) {
        if (n < 8)
            ids[n] = e.id;
        n++;
        if (e.name_length == 6 && !memcmp(e.name, "target", 6)) {
            *target = e.id;
            *in_target = e.entries;
        }
    }
    return n;
}

static void one_osg(int dump)
{
    struct oofs_check_result r;
    struct blob a;
    struct osg_in in;
    const struct blob *src = &arch[rnd(3)];
    uint32_t before[8], after[8], nb, na, target, t2, in_t = 0, in_t2 = 0, id;
    char why[600];
    int k, n = 1 + (int)rnd(4), err;

    n_osg++;
    a.cap = src->len + 512;
    a.len = src->len;
    a.p = malloc(a.cap);
    if (!a.p)
        abort();
    memcpy(a.p, src->p, src->len);
    for (k = 0; k < n; k++)
        mutate_osg(&a);
    if (rnd(4))
        fix_crcs(a.p, 0, a.len, 0);
    if (dump) {
        char fn[64];
        FILE *f;
        snprintf(fn, sizeof fn, "fuzz-%lu.oos", iter);
        f = fopen(fn, "wb");
        if (f) {
            fwrite(a.p, 1, a.len, f);
            fclose(f);
            fprintf(stderr, "fuzz: wrote %s\n", fn);
        }
    }
    ram.dev.sectors = TSEC;
    memcpy(ram.data, timg, (size_t)TSEC * 512);
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    if (oofs_mount(&v, 0))
        abort();
    nb = root_census(before, &target, &in_t);
    in.get = blob_get;
    in.user = &a;
    in.size = a.len;
    err = osg_unpack(&v, &in, target, 0, 0, &id, why, sizeof why);
    if (verbose)
        fprintf(stderr, "fuzz: unpack: %d %s\n", err, err ? why : "");
    if (err && !why[0])
        finding("an unpack refused with no reason given", err);
    n_osg_ok += err == OOFS_OK;
    na = root_census(after, &t2, &in_t2);
    if (na != nb || memcmp(before, after, sizeof before[0] * (nb < 8 ? nb : 8)) || t2 != target)
        finding("an unpack changed the root's entries", (long)na);
    if (in_t2 != (err ? 0u : 1u))
        finding("an unpack left the target folder with the wrong count of entries", (long)in_t2);
    if (oofs_unmount(&v))
        finding("unmount failed after an unpack", 0);
    if (oofs_check(&v, 0, 0, 0, &r) != OOFS_OK || r.errors)
        finding("fsck finds errors after an unpack", (long)r.errors);
    free(a.p);
}

int main(int argc, char **argv)
{
    unsigned long seed = 1, iters = 2000, only = 0, secs = 0;
    int i, opt;
    time_t start;

    while ((opt = getopt(argc, argv, "s:i:t:x:v")) != -1) {
        switch (opt) {
        case 's': seed = strtoul(optarg, 0, 0); break;
        case 'i': iters = strtoul(optarg, 0, 0); break;
        case 't': secs = strtoul(optarg, 0, 0); iters = ~0UL; break;
        case 'x': only = strtoul(optarg, 0, 0); iters = only + 1; break;
        case 'v': verbose = 1; break;
        default:
            fprintf(stderr, "usage: fuzz [-s seed] [-i iterations] [-t seconds] [-x iteration] [-v]\n");
            return 2;
        }
    }
    if (oofs_ramdev_init(&ram, 8192))
        return 2;
    make_seed(&seeds[0], 4096, 10, 11, 90, 1, 0);       /* 2 MiB, 2 KiB nodes, long names: a deep tree */
    make_seed(&seeds[1], 2048, 9, 12, 30, 0, 0);        /* 1 MiB, 512-byte blocks */
    make_seed(&seeds[2], 8192, 12, 13, 120, 1, 0);      /* 4 MiB, 4 KiB blocks, 8 KiB nodes */
    make_seed(&seeds[3], 2048, 10, 12, 0, 0, 0);        /* a new volume */
    make_seed(&seeds[4], 4096, 10, 11, 25, 0, -4);      /* four fragmented files: overflow records */
    make_seed(&seeds[5], 4096, 11, 11, 60, 0, 5);       /* 2 KiB blocks, short names, files of data */
    make_seed(&seeds[6], 8192, 9, 11, 150, 1, -3);      /* 512-byte blocks, fragmented files */
    make_catalog_seed(&seeds[7]);                       /* a catalog past the header's 8 extents */
    make_osg_seeds();                                   /* OO-Single files packed from three of them (F7) */
    signal(SIGALRM, on_alarm);
    start = time(0);
    rng = seed * 0x9E3779B97F4A7C15ULL + 1;
    for (iter = only; iter < iters; iter++) {
        const struct seed *s;
        /* each iteration draws from its own stream, so that -x reproduces one alone */
        rng = (seed * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)(iter + 1) * 0xD1B54A32D192ED03ULL);
        if (!rng)
            rng = 1;
        rnd(1);
        s = &seeds[rnd(NSEEDS)];
        if (verbose)
            fprintf(stderr, "fuzz: iteration %lu\n", iter);
        alarm(10);
        if (iter % 4 == 3)
            one_osg(only != 0);
        else
            one(s, only != 0);
        alarm(0);
        if (secs && (unsigned long)(time(0) - start) >= secs) {
            iter++;
            break;
        }
    }
    for (i = 0; i < NSEEDS; i++)
        free(seeds[i].img);
    for (i = 0; i < 3; i++)
        free(arch[i].p);
    free(timg);
    oofs_ramdev_free(&ram);
    printf("fuzz: %lu iterations from seed %lu in %lds, %lu findings\n", iter - only, seed,
           (long)(time(0) - start), findings);
    printf("fuzz: %lu found clean by fsck, %lu mounted read-only, %lu read-write, %lu repaired by -y\n", n_clean,
           n_ro, n_rw, n_fixed);
    printf("fuzz: %lu OO-Single files unpacked, %lu of them whole (the rest refused)\n", n_osg, n_osg_ok);
    return findings != 0;
}
