/* mkfs.oofs: make an OOFS volume (format version 1) in an image file or on a device. */
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE        /* flock(): macOS hides it when only POSIX is asked for */
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "oofs.h"
#include "oofs_host.h"

static void usage(void)
{
    fprintf(stderr,
            "usage: mkfs.oofs [-s size] [-b block] [-n node] [-l lognodes] [-L name] [-T time] [-q] image\n"
            "  -s size      the volume's size (bytes, or with K, M, G, T); default the image's. An image file\n"
            "               is created or resized to it\n"
            "  -b block     block size, 512 to 65536 (default 1024 under 64 MiB, else 4096)\n"
            "  -n node      B-tree node size, 2048, 4096 or 8192 (default 4096)\n"
            "  -l lognodes  the intent log's size in nodes: 0 or 16 up (default 32, less on small volumes)\n"
            "  -L name      the volume name, 1-63 characters of Latin-1, given in UTF-8 (default OOFS)\n"
            "  -T time      the creation time, YYYY-MM-DDTHH:MM:SS (default now; for reproducible images)\n"
            "               SOURCE_DATE_EPOCH, if set and no -T: the time, as seconds since 1970, UTC\n"
            "  -q           quiet\n");
    exit(2);
}

static int parse_size(const char *s, uint64_t *out)
{
    char *end;
    unsigned long long n;
    int shift = 0;

    errno = 0;
    n = strtoull(s, &end, 10);
    if (errno || end == s)
        return -1;
    switch (*end) {
    case 0: break;
    case 'k': case 'K': shift = 10; end++; break;
    case 'm': case 'M': shift = 20; end++; break;
    case 'g': case 'G': shift = 30; end++; break;
    case 't': case 'T': shift = 40; end++; break;
    default: return -1;
    }
    if (*end || (shift && n > (~0ULL >> shift)))
        return -1;
    *out = (uint64_t)n << shift;
    return 0;
}

static int shift_of(uint64_t n)
{
    int s = 0;

    if (n == 0 || (n & (n - 1)))
        return -1;
    while ((1ULL << s) != n)
        s++;
    return s;
}

/* UTF-8 to Latin-1: -1 for bad UTF-8 or a character past U+00FF. */
static int to_latin1(const char *in, uint8_t *out, size_t max, size_t *len)
{
    const uint8_t *p = (const uint8_t *)in;
    size_t n = 0;

    while (*p) {
        unsigned c;
        if (*p < 0x80) {
            c = *p++;
        } else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            c = ((unsigned)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
            if (c < 0x80)
                return -1;
            p += 2;
        } else {
            return -1;
        }
        if (c > 0xFF || n == max)
            return -1;
        out[n++] = (uint8_t)c;
    }
    *len = n;
    return 0;
}

int main(int argc, char **argv)
{
    static uint8_t node[OOFS_NODE_BUFS * OOFS_NODE_MAX];
    struct oofs v;
    struct oofs_filedev f;
    struct oofs_hostclock clk = { 0 };
    struct oofs_mkfs_opts o;
    struct oofs_hdr *h;
    struct stat st;
    uint64_t size = 0, bsize = 0, nsize = 4096, total;
    long lognodes = -1;
    const char *name = "OOFS", *path;
    uint8_t lname[OOFS_VOLNAME_MAX + 1];
    size_t lname_len;
    int opt, quiet = 0, have_size = 0, bs, ns, err;

    while ((opt = getopt(argc, argv, "s:b:n:l:L:T:q")) != -1) {
        switch (opt) {
        case 's':
            if (parse_size(optarg, &size) || size == 0) {
                fprintf(stderr, "mkfs.oofs: bad size %s\n", optarg);
                return 2;
            }
            have_size = 1;
            break;
        case 'b':
            if (parse_size(optarg, &bsize) || shift_of(bsize) < OOFS_BLOCK_SHIFT_MIN
                || shift_of(bsize) > OOFS_BLOCK_SHIFT_MAX) {
                fprintf(stderr, "mkfs.oofs: the block size is a power of two from 512 to 65536\n");
                return 2;
            }
            break;
        case 'n':
            if (parse_size(optarg, &nsize) || shift_of(nsize) < OOFS_NODE_SHIFT_MIN
                || shift_of(nsize) > OOFS_NODE_SHIFT_MAX) {
                fprintf(stderr, "mkfs.oofs: the node size is 2048, 4096 or 8192\n");
                return 2;
            }
            break;
        case 'l': {
            char *end;
            lognodes = strtol(optarg, &end, 10);
            if (*end || end == optarg || lognodes < 0 || lognodes > 65535 || (lognodes > 0 && lognodes < 16)) {
                fprintf(stderr, "mkfs.oofs: the log is 0 nodes, or 16 to 65535\n");
                return 2;
            }
            break;
        }
        case 'L': name = optarg; break;
        case 'T':
            if (oofs_hostclock_parse(&clk, optarg)) {
                fprintf(stderr, "mkfs.oofs: bad time %s (YYYY-MM-DDTHH:MM:SS, 1980-2107)\n", optarg);
                return 2;
            }
            break;
        case 'q': quiet = 1; break;
        default: usage();
        }
    }
    if (optind != argc - 1)
        usage();
    path = argv[optind];
    if (oofs_hostclock_env(&clk)) {
        fprintf(stderr, "mkfs.oofs: bad SOURCE_DATE_EPOCH %s (seconds since 1970, UTC, 1980-2107)\n",
                getenv("SOURCE_DATE_EPOCH"));
        return 2;
    }

    if (to_latin1(name, lname, OOFS_VOLNAME_MAX, &lname_len)
        || oofs_name_check(lname, (uint16_t)lname_len, OOFS_VOLNAME_MAX)) {
        fprintf(stderr, "mkfs.oofs: the volume name must be 1-63 Latin-1 characters (63 bytes at most in "
                        "UTF-8), with no control character, '/', ':', no-break space or soft hyphen, and not "
                        "'.' or '..'\n");
        return 2;
    }

    /* The image: an existing device or file, or a new file when a size is given. */
    if (stat(path, &st) == 0) {
        if (S_ISREG(st.st_mode) && have_size && (uint64_t)st.st_size != size) {
            int fd = open(path, O_RDWR);
            if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) < 0) {
                fprintf(stderr, "mkfs.oofs: %s: in use (mounted by oofs-fuse?)\n", path);
                return 1;
            }
            if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
                fprintf(stderr, "mkfs.oofs: %s: %s\n", path, strerror(errno));
                return 1;
            }
            close(fd);
        }
    } else if (errno == ENOENT && have_size) {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
            fprintf(stderr, "mkfs.oofs: %s: %s\n", path, strerror(errno));
            return 1;
        }
        close(fd);
        st.st_mode = S_IFREG;
    } else {
        fprintf(stderr, "mkfs.oofs: %s: %s%s\n", path, strerror(errno),
                errno == ENOENT ? " (give -s to make a new image)" : "");
        return 1;
    }
    if (oofs_filedev_open(&f, path, 0) < 0) {
        fprintf(stderr, "mkfs.oofs: %s: %s\n", path,
                errno == EFBIG ? "over 2 TiB, past a 32-bit sector number" : strerror(errno));
        return 1;
    }
    if (oofs_filedev_lock(&f, 1)) {
        fprintf(stderr, "mkfs.oofs: %s: in use (mounted by oofs-fuse?)\n", path);
        return 1;
    }
    if (!have_size)
        size = f.bytes;
    if (!S_ISREG(st.st_mode) && have_size && size != f.bytes) {
        fprintf(stderr, "mkfs.oofs: %s: a volume fills its device until the partition map is settled; "
                        "drop -s\n", path);
        return 1;
    }
    if (size > f.bytes) {
        fprintf(stderr, "mkfs.oofs: %s holds %llu bytes, less than the size asked\n", path,
                (unsigned long long)f.bytes);
        return 1;
    }

    if (!bsize)
        bsize = size < (64ULL << 20) ? 1024 : 4096;
    bs = shift_of(bsize);
    ns = shift_of(nsize);
    total = size >> bs;
    if (total > 0xFFFFFFFFULL) {
        fprintf(stderr, "mkfs.oofs: %llu blocks: past 2^32 - 1; give a larger block size\n",
                (unsigned long long)total);
        return 1;
    }
    memset(&o, 0, sizeof o);
    o.total_blocks = (uint32_t)total;
    o.block_shift = (uint8_t)bs;
    o.node_shift = (uint8_t)ns;
    o.log_nodes = lognodes >= 0 ? (uint16_t)lognodes : oofs_mkfs_default_log(o.total_blocks, o.block_shift,
                                                                               o.node_shift);
    o.name = lname;
    o.name_length = (uint8_t)lname_len;

    oofs_init(&v, &f.dev, oofs_hostclock, &clk, node, OOFS_NODE_MAX);
    err = oofs_mkfs(&v, &o);
    oofs_filedev_close(&f);
    if (err) {
        fprintf(stderr, "mkfs.oofs: %s: %s%s\n", path, oofs_strerror(err),
                err == OOFS_ENOSPC ? " (the volume is too small for its structures)" : "");
        return 1;
    }
    if (!quiet) {
        h = &v.hdr;
        printf("%s: OOFS version %u volume \"%s\"\n", path, OOFS_VERSION, name);
        printf("  %lu blocks of %lu bytes (%llu bytes), nodes of %lu bytes\n", (unsigned long)h->total_blocks,
               1UL << h->block_shift, (unsigned long long)h->total_blocks << h->block_shift,
               1UL << h->node_shift);
        printf("  bitmap        blocks %lu-%lu\n", (unsigned long)h->bitmap_start,
               (unsigned long)(h->bitmap_start + h->bitmap_blocks - 1));
        if (h->log_blocks)
            printf("  intent log    blocks %lu-%lu (%u nodes)\n", (unsigned long)h->log_start,
                   (unsigned long)(h->log_start + h->log_blocks - 1), o.log_nodes);
        else
            printf("  intent log    none\n");
        printf("  extents tree  blocks %lu-%lu\n", (unsigned long)h->extents_extents[0].start,
               (unsigned long)(h->extents_extents[0].start + h->extents_extents[0].count - 1));
        printf("  catalog       blocks %lu-%lu\n", (unsigned long)h->catalog_extents[0].start,
               (unsigned long)(h->catalog_extents[0].start + h->catalog_extents[0].count - 1));
        printf("  alternate     block %lu\n", (unsigned long)(h->total_blocks - 1));
        printf("  %lu blocks free\n", (unsigned long)h->free_blocks);
    }
    return 0;
}
