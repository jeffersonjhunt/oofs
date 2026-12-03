/* fuzz.c: a mutation fuzzer of our own for mount, the catalog's walk and fsck (gcc has no libFuzzer, and AFL++
 * isn't installed here; the design asks for one or the other, and this does their job for these targets).
 *
 * Seed volumes are made in memory with the library: 2, 4 and 8 KiB nodes, block sizes from 512 bytes to 4 KiB,
 * catalogs of nested folders and files with names short and long (a deep tree at 2 KiB), an empty volume, and one
 * with records in the extents tree. Each iteration takes a seed, damages it (bits, bytes, 16- and 32-bit fields
 * set to telling values, runs copied or zeroed), mostly in the catalog's nodes, the rest in the extents tree, the
 * headers (their CRC usually made good again, so the damage reaches what is behind them) and the bitmap, then:
 *
 *   - fsck without repairs (oofs_check);
 *   - mount read-only, and walk everything: readdir of every folder reached, each entry by ID, by name and by path;
 *   - fsck with repairs, and fsck again;
 *   - mount read-write, a few creates, renames and removes, unmount, fsck.
 *
 * A bad volume must be refused or reported, never crash (run it in the sanitizer build) or hang (a 10-second alarm
 * an iteration). And where the first fsck finds nothing wrong, the library must keep it so: no call may fail with
 * OOFS_ECORRUPT or OOFS_EIO, and fsck after the changes must find it clean.
 *
 *   fuzz [-s seed] [-i iterations] [-t seconds] [-x iteration] [-v]
 *
 * -x runs one iteration and writes its damaged image to fuzz-<iteration>.img, to reproduce a finding. */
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

#define NSEEDS      6
#define MAXREG      24

struct region { uint32_t off, len; };       /* bytes of the image */

struct seed {
    uint32_t sectors;
    uint8_t *img;
    struct region cat[MAXREG], ext[MAXREG], other[4];
    int ncat, next, nother;
    uint16_t N;
    uint32_t cat_nodes;
};

static struct seed seeds[NSEEDS];
static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 10, 0, 0 } };
static struct oofs_ramdev ram;
static struct oofs v;
static uint64_t rng;
static unsigned long iter, findings, n_clean, n_ro, n_rw, n_fixed;
static volatile sig_atomic_t alarm_iter;
static int verbose;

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

static void make_seed(struct seed *s, uint32_t sectors, uint8_t bs, uint8_t ns, int entries, int longnames,
                      int extrecs)
{
    struct oofs_mkfs_opts o;
    struct oofs_entry e;
    uint8_t name[255], rec[74];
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
    for (i = 0; i < extrecs; i++) {
        memset(rec, 0, sizeof rec);
        oofs_put32le(rec, 16 + (uint32_t)i / 4);
        oofs_put32le(rec + 6, (uint32_t)i % 4 * 3);
        oofs_put32le(rec + 10, 100 + (uint32_t)i);
        oofs_put32le(rec + 14, 1);
        if (oofs_bt_insert(&v, &v.ext, rec, 74))
            abort();
    }
    if (oofs_unmount(&v))
        abort();
    s->sectors = sectors;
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
    static const uint32_t u32s[] = { 0, 1, 2, 3, 4, 15, 16, 17, 0x7FFFFFFFUL, 0xFFFFFFFFUL, 0x80000000UL };
    uint32_t where, size = s->sectors * 512, k = rnd(100), x, len;
    uint16_t u16s[] = { 0, 1, 2, 6, 16, 80, 0xFFFF, 0x8000, 0 };
    int region = (int)k;
    int header = 0;

    u16s[8] = (uint16_t)(s->N - 6);
    if (region < 62)
        where = pick(s->cat, s->ncat);
    else if (region < 72)
        where = pick(s->ext, s->next);
    else if (region < 82) {
        where = pick(&s->other[0], 1);
        header = 1;
    } else if (region < 86)
        where = pick(&s->other[1], 1);
    else if (region < 95)
        where = pick(&s->other[2], 1);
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
            x = rnd(3) ? u32s[rnd(sizeof u32s / sizeof u32s[0])] : rnd(s->cat_nodes + 3);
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
        else if (where + s->N <= size)
            oofs_put16le(img + where + s->N - 2 - 2 * rnd(12), (uint16_t)rnd(s->N));
        break;
    }
    if (header && rnd(5)) {                                 /* the CRC made good, so the damage goes deeper */
        uint8_t *h = img + 1024;
        oofs_put32le(h + 0x1FC, oofs_crc32(0, h, 0x1FC));
    }
}

/* ---- the targets ---- */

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
            if (e.kind == OOFS_KIND_FOLDER && sp < 256)
                stack[sp++] = e.id;
            err = oofs_readdir(&v, f, &e, &e);
        }
    }
    oofs_resolve(&v, (const uint8_t *)"/a/../b/./c", 11, &g);
}

static int changes(int strict)
{
    struct oofs_entry e;
    uint8_t name[255], other[255];
    int i, err, bad = 0;
    uint16_t n;

    for (i = 0; i < 6; i++) {
        n = mkname(name, 1000 + rnd(50), (uint16_t)(1 + rnd(rnd(4) ? 20 : 250)));
        switch (rnd(4)) {
        case 0:
        case 1:
            err = oofs_create(&v, rnd(3) ? OOFS_ID_ROOT : 16 + rnd(20), name, n,
                              rnd(2) ? OOFS_KIND_FILE : OOFS_KIND_FOLDER, &e);
            break;
        case 2:
            err = oofs_rename(&v, OOFS_ID_ROOT, name, n, rnd(2) ? OOFS_ID_ROOT : 16 + rnd(20), other,
                              mkname(other, 2000 + rnd(50), (uint16_t)(1 + rnd(30))));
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
    make_seed(&seeds[4], 4096, 10, 11, 25, 0, 120);     /* records in the extents tree */
    make_seed(&seeds[5], 4096, 11, 11, 60, 0, 0);       /* 2 KiB blocks, short names */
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
        one(s, only != 0);
        alarm(0);
        if (secs && (unsigned long)(time(0) - start) >= secs) {
            iter++;
            break;
        }
    }
    for (i = 0; i < NSEEDS; i++)
        free(seeds[i].img);
    oofs_ramdev_free(&ram);
    printf("fuzz: %lu iterations from seed %lu in %lds, %lu findings\n", iter - only, seed,
           (long)(time(0) - start), findings);
    printf("fuzz: %lu found clean by fsck, %lu mounted read-only, %lu read-write, %lu repaired by -y\n", n_clean,
           n_ro, n_rw, n_fixed);
    return findings != 0;
}
