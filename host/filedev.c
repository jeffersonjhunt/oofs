/* filedev.c: an image file or a whole device as a block device: pread, pwrite, fsync; and its lock. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#endif
#include "oofs_host.h"

static int io(int fd, uint32_t lba, uint32_t count, void *buf, int wr)
{
    uint8_t *p = buf;
    off_t off = (off_t)lba * OOFS_SECTOR;
    size_t left = (size_t)count * OOFS_SECTOR;

    while (left) {
        ssize_t n = wr ? pwrite(fd, p, left, off) : pread(fd, p, left, off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return OOFS_EIO;
        p += n;
        off += n;
        left -= (size_t)n;
    }
    return OOFS_OK;
}

static int f_read(void *user, uint32_t lba, uint32_t count, void *buf)
{
    return io(((struct oofs_filedev *)user)->fd, lba, count, buf, 0);
}

static int f_write(void *user, uint32_t lba, uint32_t count, const void *buf)
{
    return io(((struct oofs_filedev *)user)->fd, lba, count, (void *)buf, 1);
}

static int f_barrier(void *user)
{
    return fsync(((struct oofs_filedev *)user)->fd) ? OOFS_EIO : OOFS_OK;
}

int oofs_filedev_open(struct oofs_filedev *f, const char *path, int rdonly)
{
    struct stat st;

    f->fd = open(path, rdonly ? O_RDONLY : O_RDWR);
    if (f->fd < 0)
        return -1;
    if (fstat(f->fd, &st) < 0)
        goto fail;
    if (S_ISREG(st.st_mode)) {
        f->bytes = (uint64_t)st.st_size;
#ifdef BLKGETSIZE64
    } else if (S_ISBLK(st.st_mode)) {
        if (ioctl(f->fd, BLKGETSIZE64, &f->bytes) < 0)
            goto fail;
#endif
    } else {
        errno = ENODEV;
        goto fail;
    }
    if (f->bytes / OOFS_SECTOR > 0xFFFFFFFFULL) {
        errno = EFBIG;
        goto fail;
    }
    f->dev.user = f;
    f->dev.read = f_read;
    f->dev.write = f_write;
    f->dev.barrier = f_barrier;
    f->dev.sectors = (uint32_t)(f->bytes / OOFS_SECTOR);
    return 0;
fail:
    {
        int e = errno;
        close(f->fd);
        f->fd = -1;
        errno = e;
    }
    return -1;
}

void oofs_filedev_close(struct oofs_filedev *f)
{
    if (f->fd >= 0)
        close(f->fd);
    f->fd = -1;
}

int oofs_filedev_lock(struct oofs_filedev *f, int exclusive)
{
    return flock(f->fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB);
}
