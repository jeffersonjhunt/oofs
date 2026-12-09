/* dev.c: the context, the block device's calls, and the clock. */
#include <string.h>
#include "oofs_int.h"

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

/* Called as a transaction begins and as it ends (log.c), at a mount, and by any write outside a transaction. Within a
 * transaction nothing is remembered, so a change needs to say nothing itself. */
void oofs_forget(struct oofs *v)
{
    uint8_t i;

    v->held = v->held2 = 0;
    for (i = 0; i < OOFS_KEPT; i++)
        v->kept[i].id = OOFS_ID_NONE;
}

/* A read finds the intent log's latest copy of a sector it holds (log.c). */
int oofs_read_sectors(struct oofs *v, uint32_t lba, uint32_t count, void *buf)
{
    if (count == 0 || lba > v->dev->sectors || count > v->dev->sectors - lba)
        return OOFS_EIO;
    if (v->dev->read(v->dev->user, lba, count, buf))
        return OOFS_EIO;
    return v->log_end > 1 ? oofs_log_overlay(v, lba, count, buf) : OOFS_OK;
}

/* A write in a transaction goes to the intent log, but a stream's bytes (v->direct), which go to their place. */
int oofs_write_sectors(struct oofs *v, uint32_t lba, uint32_t count, const void *buf)
{
    if (count == 0 || lba > v->dev->sectors || count > v->dev->sectors - lba)
        return OOFS_EIO;
    if (!v->tx_depth)
        oofs_forget(v);
    if (v->xsec_lba - lba < count)
        v->xsec_lba = 0;                /* the extents tree's sector in hand is written over */
    if (v->tx_depth && !v->direct && v->log_lim && v->mounted == 2)
        return oofs_log_write(v, lba, count, buf);
    if (v->log_end > 1)
        oofs_log_forget(v, lba, count);
    return v->dev->write(v->dev->user, lba, count, buf) ? OOFS_EIO : OOFS_OK;
}

int oofs_barrier(struct oofs *v)
{
    if (!v->dev->barrier)
        return OOFS_OK;
    if (v->dev->barrier(v->dev->user))
        return OOFS_EIO;
    v->freed = 0;                       /* the transactions committed are durable */
    return OOFS_OK;
}

int oofs_zero_sectors(struct oofs *v, uint32_t lba, uint32_t count)
{
    uint32_t chunk = v->node_size >> OOFS_SECTOR_SHIFT;
    int err;

    if (chunk == 0)
        return OOFS_EINVAL;
    v->held = 0;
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
