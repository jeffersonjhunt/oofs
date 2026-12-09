/* mount.c: mount and unmount: the header (read, checked, CLEAN cleared and set), the intent log (replayed at
 * mount, emptied at unmount: log.c), the trees' header records, and the bitmap's cached sector. */
#include <string.h>
#include "oofs_int.h"

/* Both trees' header nodes, checked; the catalog can't be empty (it holds the root folder). The extents tree
 * first: the catalog's nodes past the header's 8 extents are found through it. */
int oofs_trees_load(struct oofs *v)
{
    const char *why;
    int err;

    oofs_xc_forget(v);
    memset(&v->cat, 0, sizeof v->cat);
    err = oofs_tree_load(v, OOFS_TREE_EXTENTS, &v->ext, &why);
    if (!err)
        err = oofs_tree_load(v, OOFS_TREE_CATALOG, &v->cat, &why);
    if (!err && v->cat.root == 0)
        err = OOFS_ECORRUPT;
    return err;
}

int oofs_mount(struct oofs *v, uint8_t flags)
{
    struct oofs_hdr *h = &v->hdr;
    uint32_t count;
    int err;

    if (v->mounted)
        return OOFS_EBUSY;
    v->remember = 0;
    oofs_forget(v);
    err = oofs_hdr_read(v, OOFS_HDR_SECTOR, h);
    if (err)
        return err;
    if (h->copy != 0 || oofs_hdr_check(h, v->dev->sectors, 0))
        return OOFS_ECORRUPT;
    if (!v->node || v->node_size < (1UL << h->node_shift))
        return OOFS_EINVAL;
    if (!(flags & OOFS_MOUNT_RDONLY) && (h->volume_flags & OOFS_VF_LOCKED))
        return OOFS_EROFS;
    if (!(flags & OOFS_MOUNT_RDONLY) && (h->volume_flags & OOFS_VF_DAMAGED))
        return OOFS_EDAMAGED;
    /* The intent log: its transactions replayed read-write; read-only, only read, the volume seen through them.
     * The header itself may be in it. */
    oofs_log_setup(v);
    err = oofs_log_scan(v);
    if (!err && v->log_replayed && !(flags & OOFS_MOUNT_RDONLY))
        err = oofs_log_checkpoint(v);
    if (!err && v->log_replayed) {
        err = oofs_hdr_read(v, OOFS_HDR_SECTOR, h);
        if (!err && (h->copy != 0 || oofs_hdr_check(h, v->dev->sectors, 0)))
            err = OOFS_ECORRUPT;
    }
    if (!err)
        err = oofs_trees_load(v);
    if (err) {
        oofs_log_off(v);
        return err;
    }
    v->bm_lba = 0;
    v->bm_dirty = 0;
    v->hdr_dirty = 0;
    v->bm_hint = 0;
    v->was_unclean = !(h->volume_flags & OOFS_VF_CLEAN);
    v->mflags = flags;
    if (flags & OOFS_MOUNT_RDONLY) {
        v->mounted = 1;
        v->remember = 1;
        return OOFS_OK;
    }
    v->mounted = 2;
    if (v->was_unclean) {
        /* The free count may be stale after a crash; the bitmap is the truth. */
        err = oofs_bm_count_free(v, &count);
        if (err) {
            v->mounted = 0;
            oofs_log_off(v);
            return err;
        }
        h->free_blocks = count;
    }
    h->volume_flags &= (uint16_t)~OOFS_VF_CLEAN;
    h->writer[0] = v->writer[0];
    h->writer[1] = v->writer[1];
    h->writer[2] = v->writer[2];
    h->writer[3] = v->writer[3];
    err = oofs_hdr_write(v, h, 0);
    if (!err)
        err = oofs_barrier(v);
    if (err) {
        v->mounted = 0;
        oofs_log_off(v);
        return err;
    }
    v->remember = 1;
    return OOFS_OK;
}

/* What a call left in the context (the bitmap's sector, the header, the trees' header records: a white-box test's
 * calls below the public ones leave them) is committed, and a barrier makes every transaction durable. */
int oofs_sync(struct oofs *v)
{
    int err;

    if (v->mounted != 2)
        return v->mounted ? OOFS_OK : OOFS_EBUSY;
    if (v->tx_depth)
        return OOFS_EBUSY;
    err = oofs_tx_begin(v);
    if (!err)
        err = oofs_tx_end(v, OOFS_OK, 1);
    if (!err)
        err = oofs_barrier(v);
    return err;
}

int oofs_unmount(struct oofs *v)
{
    int err;

    if (!v->mounted)
        return OOFS_EBUSY;
    if (v->mounted == 1) {
        v->mounted = 0;
        v->remember = 0;
        oofs_log_off(v);
        return OOFS_OK;
    }
    err = oofs_sync(v);
    if (!err)
        err = oofs_log_checkpoint(v);
    if (err)
        return err;
    /* CLEAN last: everything else is in its place */
    v->hdr.volume_flags |= OOFS_VF_CLEAN;
    err = oofs_hdr_write(v, &v->hdr, 1);
    if (!err)
        err = oofs_barrier(v);
    if (!err)
        err = oofs_hdr_write(v, &v->hdr, 0);
    if (!err)
        err = oofs_barrier(v);
    if (err)
        return err;
    v->mounted = 0;
    v->remember = 0;
    v->bm_lba = 0;
    oofs_log_off(v);
    return OOFS_OK;
}
