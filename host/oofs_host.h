/* oofs_host.h: the Linux side of liboofs's callbacks: block devices (an image file or a whole device, and RAM for
 * tests) and the clock. These may allocate; the library doesn't. */
#ifndef OOFS_HOST_H
#define OOFS_HOST_H

#include <stdint.h>
#include "oofs.h"

/* An image file or a block device. */
struct oofs_filedev {
    struct oofs_dev dev;
    int fd;
    uint64_t bytes;         /* its size */
};
/* Open path (read-write unless rdonly). 0, or -1 with errno set (EFBIG past 2 TiB). */
int  oofs_filedev_open(struct oofs_filedev *f, const char *path, int rdonly);
void oofs_filedev_close(struct oofs_filedev *f);
/* Lock it (flock) for the tool's use, without waiting: exclusive for a writer (oofs-fuse read-write, mkfs.oofs,
 * fsck.oofs -y), shared for a reader. 0, or -1 with errno EWOULDBLOCK while another holds it (a mount). */
int  oofs_filedev_lock(struct oofs_filedev *f, int exclusive);

/* RAM: a buffer of sectors, with counters and a failure switch for tests. */
struct oofs_ramdev {
    struct oofs_dev dev;
    uint8_t *data;
    uint32_t reads, writes, barriers;
    uint32_t fail_after;    /* 0 never; else the Nth write from now fails */
};
int  oofs_ramdev_init(struct oofs_ramdev *r, uint32_t sectors);   /* 0 or -1 */
void oofs_ramdev_free(struct oofs_ramdev *r);

/* The clock: the host's local time, or a fixed one when fixed is set (for reproducible images: -T, or
 * SOURCE_DATE_EPOCH). */
struct oofs_hostclock {
    int fixed;
    struct oofs_tm tm;
};
int oofs_hostclock(void *user, struct oofs_tm *tm);
/* Parse "YYYY-MM-DDTHH:MM:SS" into c as a fixed time: 0 or -1. */
int oofs_hostclock_parse(struct oofs_hostclock *c, const char *s);
/* Unless c is fixed already (-T wins), and if SOURCE_DATE_EPOCH is set, fix c at that time, a decimal count of
 * seconds since 1970, as UTC (the reproducible-builds convention). 0, or -1 if the value isn't one, or its date
 * is outside 1980-2107: an error for the tool to report, never a fall back to the real time. */
int oofs_hostclock_env(struct oofs_hostclock *c);

#endif
