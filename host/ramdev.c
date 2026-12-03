/* ramdev.c: a RAM block device for tests. */
#include <stdlib.h>
#include <string.h>
#include "oofs_host.h"

static int r_read(void *user, uint32_t lba, uint32_t count, void *buf)
{
    struct oofs_ramdev *r = user;

    if (lba > r->dev.sectors || count > r->dev.sectors - lba)
        return OOFS_EIO;
    memcpy(buf, r->data + (size_t)lba * OOFS_SECTOR, (size_t)count * OOFS_SECTOR);
    r->reads++;
    return OOFS_OK;
}

static int r_write(void *user, uint32_t lba, uint32_t count, const void *buf)
{
    struct oofs_ramdev *r = user;

    if (lba > r->dev.sectors || count > r->dev.sectors - lba)
        return OOFS_EIO;
    if (r->fail_after && --r->fail_after == 0)
        return OOFS_EIO;
    memcpy(r->data + (size_t)lba * OOFS_SECTOR, buf, (size_t)count * OOFS_SECTOR);
    r->writes++;
    return OOFS_OK;
}

static int r_barrier(void *user)
{
    ((struct oofs_ramdev *)user)->barriers++;
    return OOFS_OK;
}

int oofs_ramdev_init(struct oofs_ramdev *r, uint32_t sectors)
{
    memset(r, 0, sizeof *r);
    r->data = calloc(sectors, OOFS_SECTOR);
    if (!r->data)
        return -1;
    r->dev.user = r;
    r->dev.read = r_read;
    r->dev.write = r_write;
    r->dev.barrier = r_barrier;
    r->dev.sectors = sectors;
    return 0;
}

void oofs_ramdev_free(struct oofs_ramdev *r)
{
    free(r->data);
    r->data = NULL;
}
