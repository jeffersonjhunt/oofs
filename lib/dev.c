/* dev.c: the context, the block device's calls, and the clock. */
#include <string.h>
#include "oofs.h"

void oofs_init(struct oofs *v, const struct oofs_dev *dev, oofs_clock_fn clock, void *clock_user,
               uint8_t *nodes, uint16_t node_size)
{
    memset(v, 0, sizeof *v);
    v->dev = dev;
    v->clock = clock;
    v->clock_user = clock_user;
    v->node = nodes;
    v->node2 = nodes ? nodes + node_size : 0;
    v->node_size = node_size;
    memcpy(v->writer, "OOFL", 4);
}

int oofs_read_sectors(struct oofs *v, uint32_t lba, uint32_t count, void *buf)
{
    if (count == 0 || lba > v->dev->sectors || count > v->dev->sectors - lba)
        return OOFS_EIO;
    return v->dev->read(v->dev->user, lba, count, buf) ? OOFS_EIO : OOFS_OK;
}

int oofs_write_sectors(struct oofs *v, uint32_t lba, uint32_t count, const void *buf)
{
    if (count == 0 || lba > v->dev->sectors || count > v->dev->sectors - lba)
        return OOFS_EIO;
    if (v->xsec_lba - lba < count)
        v->xsec_lba = 0;                /* the extents tree's sector in hand is written over */
    return v->dev->write(v->dev->user, lba, count, buf) ? OOFS_EIO : OOFS_OK;
}

int oofs_barrier(struct oofs *v)
{
    if (!v->dev->barrier)
        return OOFS_OK;
    return v->dev->barrier(v->dev->user) ? OOFS_EIO : OOFS_OK;
}

int oofs_zero_sectors(struct oofs *v, uint32_t lba, uint32_t count)
{
    uint32_t chunk = v->node_size >> OOFS_SECTOR_SHIFT;
    int err;

    if (chunk == 0)
        return OOFS_EINVAL;
    memset(v->node, 0, v->node_size);
    while (count) {
        uint32_t n = count < chunk ? count : chunk;
        err = oofs_write_sectors(v, lba, n, v->node);
        if (err)
            return err;
        lba += n;
        count -= n;
    }
    return OOFS_OK;
}

uint32_t oofs_now(struct oofs *v)
{
    struct oofs_tm tm;
    uint32_t date;

    if (!v->clock || v->clock(v->clock_user, &tm) || oofs_date_pack(&tm, &date))
        return 0;
    return date;
}
