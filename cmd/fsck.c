/* fsck.oofs: check an OOFS volume (format version 1) and repair what it safely may. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "oofs.h"
#include "oofs_host.h"

/* The fsck convention's exit codes */
#define FSCK_OK         0
#define FSCK_REPAIRED   1
#define FSCK_ERRORS     4
#define FSCK_OPERATION  8
#define FSCK_USAGE      16

static int quiet;

static void report(void *user, int level, const char *fmt, uint32_t a, uint32_t b)
{
    static const char *const tag[] = { "note", "error", "fixed" };

    (void)user;
    if (quiet && level == OOFS_CHK_INFO)
        return;
    printf("%s: ", tag[level]);
    printf(fmt, (unsigned long)a, (unsigned long)b);
    putchar('\n');
}

static void usage(void)
{
    fprintf(stderr,
            "usage: fsck.oofs [-n | -y] [-q] image\n"
            "  -n  check only, never write (the default)\n"
            "  -y  repair what can safely be repaired: a header from the other, the counts, folders' entries,\n"
            "      overflow records no file owns, the bitmap's bits (on a volume otherwise sound)\n"
            "  -q  only errors and repairs\n"
            "SOURCE_DATE_EPOCH, if set: the time repairs are stamped with, as seconds since 1970, UTC\n"
            "exit: 0 clean, 1 repaired, 4 errors left, 8 operational error, 16 usage\n");
    exit(FSCK_USAGE);
}

int main(int argc, char **argv)
{
    static uint8_t node[OOFS_NODE_BUFS * OOFS_NODE_MAX];
    struct oofs v;
    struct oofs_filedev f;
    struct oofs_hostclock clk = { 0 };
    struct oofs_check_result r;
    int opt, yes = 0, no = 0, err;
    uint32_t map_size;
    const char *path;

    while ((opt = getopt(argc, argv, "nyq")) != -1) {
        switch (opt) {
        case 'n': no = 1; break;
        case 'y': yes = 1; break;
        case 'q': quiet = 1; break;
        default: usage();
        }
    }
    if (optind != argc - 1 || (yes && no))
        usage();
    path = argv[optind];
    if (oofs_hostclock_env(&clk)) {
        fprintf(stderr, "fsck.oofs: bad SOURCE_DATE_EPOCH %s (seconds since 1970, UTC, 1980-2107)\n",
                getenv("SOURCE_DATE_EPOCH"));
        return FSCK_USAGE;
    }
    if (oofs_filedev_open(&f, path, !yes) < 0) {
        fprintf(stderr, "fsck.oofs: %s: %s\n", path, strerror(errno));
        return FSCK_OPERATION;
    }
    if (oofs_filedev_lock(&f, yes)) {
        fprintf(stderr, "fsck.oofs: %s: in use (mounted by oofs-fuse?)\n", path);
        oofs_filedev_close(&f);
        return FSCK_OPERATION;
    }
    oofs_init(&v, &f.dev, oofs_hostclock, &clk, node, OOFS_NODE_MAX);
    /* the ownership map: a bit for each block the device could hold, so that fsck marks owners in one pass (at
     * most 64 MiB of it: a larger volume takes a pass for each 512 Mi blocks) */
    map_size = f.dev.sectors / 8 + OOFS_SECTOR;
    if (map_size > 64UL << 20)
        map_size = 64UL << 20;
    v.chk_map = malloc(map_size);
    v.chk_map_size = v.chk_map ? map_size : 0;
    err = oofs_check(&v, yes ? OOFS_CHK_REPAIR : 0, report, NULL, &r);
    free(v.chk_map);
    oofs_filedev_close(&f);
    if (err) {
        fprintf(stderr, "fsck.oofs: %s: %s\n", path, oofs_strerror(err));
        return FSCK_OPERATION;
    }
    if (r.errors) {
        printf("%s: %lu error%s left%s\n", path, (unsigned long)r.errors, r.errors == 1 ? "" : "s",
               yes ? "" : " (nothing written: -y repairs what it may)");
        return FSCK_ERRORS;
    }
    if (r.fixed) {
        printf("%s: repaired (%lu)\n", path, (unsigned long)r.fixed);
        return FSCK_REPAIRED;
    }
    if (!quiet)
        printf("%s: clean, %lu of %lu blocks free\n", path, (unsigned long)v.hdr.free_blocks,
               (unsigned long)v.hdr.total_blocks);
    return FSCK_OK;
}
