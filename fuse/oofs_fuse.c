/* oofs_fuse.c: oofs-fuse, an OOFS volume mounted on Linux through libfuse 3's low-level interface.
 *
 *   oofs-fuse [-f] [-d] [-s] [-o uid=N,gid=N,umask=OOO,noatime,ro] image mountpoint
 *
 * The mapping (oodos's hw/future/fs.md, "The libfuse 3 mapping"; README.md, "Mounting on Linux"):
 *
 * - A file's ID is its inode number, the root folder's 1. The driver keeps no table of inodes: every call finds
 *   its record again by the ID, through its thread, and a lookup's count needs no forget.
 * - Owner, group and mode come from the mount (uid=, gid=, umask=, as vfat's), not the volume; the LOCKED flag
 *   clears the write bits, a chmod with no write bit sets it and one with any write bit clears it. The kernel
 *   checks permissions (default_permissions).
 * - Dates are the volume's, local time at two-second steps; the change time is the modification date.
 * - Names are UTF-8 to Linux and Latin-1 on the volume, turned at this boundary (fmap.c).
 * - One thread: the library is written for a single-threaded system, so the session loop is libfuse's
 *   single-threaded one whatever the command line says (-s is accepted, and is what it does anyway).
 * - The image is locked (flock) while mounted: exclusively read-write, shared read-only.
 * - A file unlinked (or replaced by a rename) while it is open is moved to a hidden folder at the root,
 *   ORPHANS, and removed at its last release; the folder is emptied and removed at mount and at unmount
 *   (format.md, point 39).
 *
 * - Extended attributes (F5): user.oofs.type, .creator, .flags, .finder, .crtime and .backup, and each item of the
 *   attribute stream as user.oofs.a.TAG; user.oofs.change, a folder's change counter, is read by name and not
 *   listed. Other user.* names aren't the volume's (ENODATA, ENOTSUP to a set), and other namespaces are ENOTSUP
 *   (README.md, "Extended attributes"; format.md, point 44).
 * - A file made gets the type its extension gives (the registry's table), and a rename that changes the extension
 *   gives the new one's while the type is still the old one's (point 42).
 *
 * The birth time isn't reported: libfuse 3.17 has no statx operation; user.oofs.crtime is the creation date. */
#define FUSE_USE_VERSION 34
#define _GNU_SOURCE
#include <errno.h>
#include <fuse_lowlevel.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include "oofs.h"
#include "oofs_host.h"
#include "fmap.h"

#define ORPHANS     ".oofs-orphans"     /* the root folder's hidden name for files unlinked while open */
#define ORPHANS_LEN (sizeof ORPHANS - 1)
#define TIMEOUT     1.0                 /* the kernel's attribute and entry cache, in seconds */
#define READ_MAX    (1u << 20)

/* ---- The mount ---- */

struct opens {                          /* a file's open count, while it is open */
    uint32_t id, count;
};

static struct fs {
    struct oofs v;
    struct oofs_filedev dev;
    struct oofs_hostclock clk;
    uint8_t *nodes;
    const char *image;
    uid_t uid;
    gid_t gid;
    mode_t umask_bits;
    int ro, noatime;
    uint32_t orphans;                   /* the orphan folder's ID; 0 while there is none */
    struct opens *open;
    size_t nopen, capopen;
    uint8_t *rbuf;
    uint8_t *xbuf;                      /* an extended attribute's value, OOFS_ATTR_MAX bytes */
} fs;

static uint32_t open_count(uint32_t id)
{
    size_t i;

    for (i = 0; i < fs.nopen; i++)
        if (fs.open[i].id == id)
            return fs.open[i].count;
    return 0;
}

static int open_add(uint32_t id)
{
    size_t i;
    struct opens *n;

    for (i = 0; i < fs.nopen; i++)
        if (fs.open[i].id == id) {
            fs.open[i].count++;
            return 0;
        }
    if (fs.nopen == fs.capopen) {
        n = realloc(fs.open, (fs.capopen ? fs.capopen * 2 : 64) * sizeof *n);
        if (!n)
            return -ENOMEM;
        fs.open = n;
        fs.capopen = fs.capopen ? fs.capopen * 2 : 64;
    }
    fs.open[fs.nopen].id = id;
    fs.open[fs.nopen].count = 1;
    fs.nopen++;
    return 0;
}

/* One fewer open; the count left. */
static uint32_t open_drop(uint32_t id)
{
    size_t i;

    for (i = 0; i < fs.nopen; i++)
        if (fs.open[i].id == id) {
            if (--fs.open[i].count)
                return fs.open[i].count;
            fs.open[i] = fs.open[--fs.nopen];
            return 0;
        }
    return 0;
}

/* ---- Attributes ---- */

static void fill_attr(const struct oofs_entry *e, struct stat *st)
{
    uint32_t B = 1u << fs.v.hdr.block_shift;

    memset(st, 0, sizeof *st);
    st->st_ino = e->id;
    st->st_mode = fmap_mode(e->kind, e->flags, fs.umask_bits);
    st->st_nlink = e->kind == OOFS_KIND_FOLDER ? 2 : (fs.orphans && e->parent == fs.orphans ? 0 : 1);
    st->st_uid = fs.uid;
    st->st_gid = fs.gid;
    if (e->kind == OOFS_KIND_FILE) {
        st->st_size = e->data_length;
        st->st_blocks = (blkcnt_t)(((uint64_t)e->data_length + B - 1) / B * (B / 512));
    }
    st->st_blksize = B;
    st->st_mtime = fmap_time(e->modified);
    st->st_atime = fmap_time(e->accessed);
    st->st_ctime = st->st_mtime;
}

static int reply_err(fuse_req_t req, int oofs_err)
{
    return fuse_reply_err(req, fmap_errno(oofs_err));
}

static void reply_entry(fuse_req_t req, const struct oofs_entry *e)
{
    struct fuse_entry_param p;

    memset(&p, 0, sizeof p);
    p.ino = e->id;
    p.generation = 0;                   /* IDs are never given twice */
    p.attr_timeout = TIMEOUT;
    p.entry_timeout = TIMEOUT;
    fill_attr(e, &p.attr);
    fuse_reply_entry(req, &p);
}

/* A name from the kernel, for the folder parent: its length in out, or a negative errno. The orphan folder's
 * name at the root is the driver's (ENOENT to a lookup, EPERM to a change). */
static int name_in(fuse_ino_t parent, const char *name, uint8_t *out, int changing)
{
    int n = fmap_name_in(name, strlen(name), out);

    if (n > 0 && parent == OOFS_ID_ROOT && (size_t)n == ORPHANS_LEN && !memcmp(out, ORPHANS, ORPHANS_LEN))
        return changing ? -EPERM : -ENOENT;
    return n;
}

/* ---- The orphan folder ---- */

static int orphans_make(void)
{
    struct oofs_entry e;
    int err;

    if (fs.orphans)
        return 0;
    err = oofs_create(&fs.v, OOFS_ID_ROOT, (const uint8_t *)ORPHANS, ORPHANS_LEN, OOFS_KIND_FOLDER, &e);
    if (err == OOFS_EEXIST)
        err = oofs_lookup(&fs.v, OOFS_ID_ROOT, (const uint8_t *)ORPHANS, ORPHANS_LEN, &e);
    if (err)
        return err;
    e.flags |= OOFS_FL_HIDDEN | OOFS_FL_SYSTEM;
    err = oofs_set(&fs.v, e.id, OOFS_SET_FLAGS, &e);
    if (!err)
        fs.orphans = e.id;
    return err;
}

/* The orphan's name: its ID in hex. */
static uint16_t orphan_name(uint32_t id, uint8_t *out)
{
    return (uint16_t)snprintf((char *)out, 9, "%08lx", (unsigned long)id);
}

/* Move a file that is open out of its folder, into the orphan folder. */
static int orphan(uint32_t parent, const uint8_t *name, uint16_t len, uint32_t id)
{
    uint8_t on[9];
    uint16_t n = orphan_name(id, on);
    int err = orphans_make();

    if (!err)
        err = oofs_rename(&fs.v, parent, name, len, fs.orphans, on, n);
    return err;
}

/* Empty the orphan folder and remove it (at mount, after a crash, and at unmount). */
static int orphans_clear(void)
{
    struct oofs_entry o, e;
    int err;

    err = oofs_lookup(&fs.v, OOFS_ID_ROOT, (const uint8_t *)ORPHANS, ORPHANS_LEN, &o);
    if (err == OOFS_ENOENT) {
        fs.orphans = 0;
        return 0;
    }
    if (err)
        return err;
    if (o.kind != OOFS_KIND_FOLDER)
        return OOFS_ECORRUPT;
    while (!(err = oofs_readdir(&fs.v, o.id, 0, &e))) {
        err = oofs_remove(&fs.v, o.id, e.name, e.name_length);
        if (err)
            return err;
    }
    if (err != OOFS_ENOENT)
        return err;
    err = oofs_remove(&fs.v, OOFS_ID_ROOT, (const uint8_t *)ORPHANS, ORPHANS_LEN);
    if (!err)
        fs.orphans = 0;
    return err;
}

/* ---- Groups: one request's library calls as one transaction (F6) ---- */

/* End a group: what a failed one undid may include the orphan folder it made, so fs.orphans is checked again. */
static int group_end(int err)
{
    struct oofs_entry o;

    err = oofs_end(&fs.v, err);
    if (err && fs.orphans && (oofs_get(&fs.v, fs.orphans, &o) || o.kind != OOFS_KIND_FOLDER))
        fs.orphans = 0;
    return err;
}

/* A group that met a full intent log is tried once more, on the log the library emptied for it (OOFS_EAGAIN);
 * a second time it is too large: ENOSPC. */
#define GROUP(err, body)                                                    \
    do {                                                                    \
        int try_;                                                           \
        for (try_ = 0; try_ < 2; try_++) {                                  \
            oofs_begin(&fs.v);                                              \
            body;                                                           \
            err = group_end(err);                                           \
            if (err != OOFS_EAGAIN)                                         \
                break;                                                      \
        }                                                                   \
        if (err == OOFS_EAGAIN)                                             \
            err = OOFS_ENOSPC;                                              \
    } while (0)

/* ---- Lookup and attributes ---- */

static void op_lookup(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    uint8_t n[OOFS_NAME_MAX];
    struct oofs_entry e;
    int len = name_in(parent, name, n, 0), err;

    if (len < 0) {
        fuse_reply_err(req, len == -ENAMETOOLONG ? ENAMETOOLONG : ENOENT);
        return;
    }
    err = oofs_lookup(&fs.v, (uint32_t)parent, n, (uint16_t)len, &e);
    if (err)
        reply_err(req, err);
    else
        reply_entry(req, &e);
}

static void op_forget(fuse_req_t req, fuse_ino_t ino, uint64_t nlookup)
{
    (void)ino;
    (void)nlookup;
    fuse_reply_none(req);
}

static void op_getattr(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    struct oofs_entry e;
    struct stat st;
    int err = oofs_get(&fs.v, (uint32_t)ino, &e);

    (void)fi;
    if (err) {
        reply_err(req, err);
        return;
    }
    fill_attr(&e, &st);
    fuse_reply_attr(req, &st, TIMEOUT);
}

/* A time set: ts, or now (UTIME_NOW) by the volume's clock, as the library's own dates are. */
static uint32_t date_of(const struct timespec *ts, int now)
{
    uint32_t d = now ? oofs_now(&fs.v) : 0;

    return d ? d : fmap_date(now ? time(NULL) : ts->tv_sec);
}

static void op_setattr(fuse_req_t req, fuse_ino_t ino, struct stat *attr, int to_set, struct fuse_file_info *fi)
{
    struct oofs_entry e;
    struct oofs_file f;
    struct stat st;
    uint8_t which = 0;
    int err;

    (void)fi;
    err = oofs_get(&fs.v, (uint32_t)ino, &e);
    if (err) {
        reply_err(req, err);
        return;
    }
    if (((to_set & FUSE_SET_ATTR_UID) && attr->st_uid != fs.uid)
        || ((to_set & FUSE_SET_ATTR_GID) && attr->st_gid != fs.gid)) {
        fuse_reply_err(req, EPERM);     /* the owner and group are the mount's */
        return;
    }
    if (fs.ro && (to_set & (FUSE_SET_ATTR_MODE | FUSE_SET_ATTR_SIZE | FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_MTIME
                            | FUSE_SET_ATTR_ATIME_NOW | FUSE_SET_ATTR_MTIME_NOW))) {
        fuse_reply_err(req, EROFS);
        return;
    }
    if (to_set & FUSE_SET_ATTR_SIZE) {
        if (e.kind != OOFS_KIND_FILE) {
            fuse_reply_err(req, EISDIR);
            return;
        }
        if (attr->st_size < 0 || (uint64_t)attr->st_size > OOFS_LENGTH_MAX) {
            fuse_reply_err(req, attr->st_size < 0 ? EINVAL : EFBIG);
            return;
        }
    }
    if (to_set & FUSE_SET_ATTR_MODE) {
        e.flags = fmap_chmod(e.flags, attr->st_mode);
        which |= OOFS_SET_FLAGS;
    }
    if (to_set & (FUSE_SET_ATTR_MTIME | FUSE_SET_ATTR_MTIME_NOW)) {
        e.modified = date_of(&attr->st_mtim, to_set & FUSE_SET_ATTR_MTIME_NOW);
        which |= OOFS_SET_MODIFIED;
    }
    if (to_set & (FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_ATIME_NOW)) {
        e.accessed = date_of(&attr->st_atim, to_set & FUSE_SET_ATTR_ATIME_NOW);
        which |= OOFS_SET_ACCESSED;
    }
    /* the size and the rest as one: all of them or none */
    GROUP(err, {
        err = 0;
        if (to_set & FUSE_SET_ATTR_SIZE) {
            err = oofs_open(&fs.v, e.id, &f);
            if (!err)
                err = oofs_truncate(&fs.v, &f, (uint32_t)attr->st_size);
        }
        if (!err && which)
            err = oofs_set(&fs.v, e.id, which, &e);
    });
    if (err) {
        reply_err(req, err);
        return;
    }
    err = oofs_get(&fs.v, (uint32_t)ino, &e);
    if (err) {
        reply_err(req, err);
        return;
    }
    fill_attr(&e, &st);
    fuse_reply_attr(req, &st, TIMEOUT);
}

/* ---- Folders ---- */

struct dirh {
    uint32_t id;
    off_t next;                         /* the offset the last reply ended at */
    int have_last;
    struct oofs_entry last;             /* the last entry given, to go on after */
};

static void op_opendir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    struct oofs_entry e;
    struct dirh *d;
    int err = oofs_get(&fs.v, (uint32_t)ino, &e);

    if (err) {
        reply_err(req, err);
        return;
    }
    if (e.kind != OOFS_KIND_FOLDER) {
        fuse_reply_err(req, ENOTDIR);
        return;
    }
    d = calloc(1, sizeof *d);
    if (!d) {
        fuse_reply_err(req, ENOMEM);
        return;
    }
    d->id = e.id;
    fi->fh = (uint64_t)(uintptr_t)d;
    fuse_reply_open(req, fi);
}

/* Add one name to the reply buffer: 0 if it didn't fit. */
static size_t add(fuse_req_t req, char *buf, size_t size, size_t pos, const char *name, uint32_t id,
                  uint16_t kind, off_t next)
{
    struct stat st;
    size_t need;

    memset(&st, 0, sizeof st);
    st.st_ino = id;
    st.st_mode = kind == OOFS_KIND_FOLDER ? S_IFDIR : S_IFREG;
    need = fuse_add_direntry(req, buf + pos, size - pos, name, &st, next);
    return need > size - pos ? 0 : need;
}

/* Offsets: 1 after ".", 2 after "..", then 3 up after each entry, in the catalog's order. A reply that ends at
 * offset k is followed by a call at k, which goes on after the last entry given; any other offset starts again
 * and skips. */
static void op_readdir(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, struct fuse_file_info *fi)
{
    struct dirh *d = (struct dirh *)(uintptr_t)fi->fh;
    char *buf = malloc(size), name[2 * OOFS_NAME_MAX + 1];
    struct oofs_entry e, cur, self;
    uint32_t up = OOFS_ID_ROOT;
    size_t pos = 0, n;
    off_t at = 2;
    int err = 0, have_cur = 0;

    (void)ino;
    if (!buf) {
        fuse_reply_err(req, ENOMEM);
        return;
    }
    if (off < 2)
        d->have_last = 0;
    if (off == 0) {
        n = add(req, buf, size, pos, ".", d->id, OOFS_KIND_FOLDER, 1);
        if (!n)
            goto done;
        pos += n;
        off = 1;
    }
    if (off == 1) {
        if (d->id != OOFS_ID_ROOT && !oofs_get(&fs.v, d->id, &self))
            up = self.parent;
        n = add(req, buf, size, pos, "..", up, OOFS_KIND_FOLDER, 2);
        if (!n)
            goto done;
        pos += n;
        off = 2;
    }
    if (d->have_last && off == d->next) {
        cur = d->last;                  /* go on after the last entry given */
        have_cur = 1;
        at = off;
    }
    for (;;) {
        err = oofs_readdir(&fs.v, d->id, have_cur ? &cur : 0, &e);
        if (err)
            break;
        cur = e;
        have_cur = 1;
        if (d->id == OOFS_ID_ROOT && e.name_length == ORPHANS_LEN && !memcmp(e.name, ORPHANS, ORPHANS_LEN))
            continue;                   /* the driver's own */
        if (at < off) {
            at++;                       /* given before a seek */
            continue;
        }
        fmap_name_out(e.name, e.name_length, name);
        n = add(req, buf, size, pos, name, e.id, e.kind, at + 1);
        if (!n)
            break;                      /* the next call goes on after the last one given */
        pos += n;
        at++;
        d->last = e;
        d->have_last = 1;
        d->next = at;
    }
    if (err && err != OOFS_ENOENT && pos == 0) {
        free(buf);
        reply_err(req, err);
        return;
    }
done:
    fuse_reply_buf(req, buf, pos);
    free(buf);
}

static void op_releasedir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    (void)ino;
    free((void *)(uintptr_t)fi->fh);
    fuse_reply_err(req, 0);
}

static void make(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode, uint16_t kind,
                 struct fuse_file_info *fi)
{
    uint8_t n[OOFS_NAME_MAX];
    struct oofs_entry e;
    int len = name_in(parent, name, n, 1), err;

    if (len < 0) {
        fuse_reply_err(req, -len);
        return;
    }
    /* the record, its type and its lock as one: a crash leaves the entry whole or not there */
    GROUP(err, {
        err = oofs_create(&fs.v, (uint32_t)parent, n, (uint16_t)len, kind, &e);
        if (!err && kind == OOFS_KIND_FILE)
            err = oofs_type_arrived(&fs.v, e.id);  /* the type its extension gives (point 17) */
        if (!err && !(mode & 0222)) {
            e.flags |= OOFS_FL_LOCKED;  /* made without a write bit: locked, as vfat makes it read-only */
            err = oofs_set(&fs.v, e.id, OOFS_SET_FLAGS, &e);
        }
    });
    if (!err)
        err = oofs_get(&fs.v, e.id, &e);
    if (err) {
        reply_err(req, err);
        return;
    }
    if (fi) {
        struct fuse_entry_param p;
        if (open_add(e.id)) {
            fuse_reply_err(req, ENOMEM);
            return;
        }
        memset(&p, 0, sizeof p);
        p.ino = e.id;
        p.attr_timeout = TIMEOUT;
        p.entry_timeout = TIMEOUT;
        fill_attr(&e, &p.attr);
        fi->keep_cache = 1;
        if (fuse_reply_create(req, &p, fi))
            open_drop(e.id);
        return;
    }
    reply_entry(req, &e);
}

static void op_mkdir(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode)
{
    make(req, parent, name, mode, OOFS_KIND_FOLDER, 0);
}

static void op_mknod(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode, dev_t rdev)
{
    (void)rdev;
    if (!S_ISREG(mode)) {
        fuse_reply_err(req, EPERM);     /* no device files, FIFOs or sockets */
        return;
    }
    make(req, parent, name, mode, OOFS_KIND_FILE, 0);
}

static void op_create(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode, struct fuse_file_info *fi)
{
    if (!S_ISREG(mode)) {
        fuse_reply_err(req, EPERM);
        return;
    }
    make(req, parent, name, mode, OOFS_KIND_FILE, fi);
}

/* Remove parent/name (whose record is e): moved to the orphan folder instead while it is open. */
static int drop(uint32_t parent, const uint8_t *n, uint16_t len, const struct oofs_entry *e)
{
    if (e->kind == OOFS_KIND_FILE && open_count(e->id))
        return orphan(parent, n, len, e->id);
    return oofs_remove(&fs.v, parent, n, len);
}

static void op_unlink(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    uint8_t n[OOFS_NAME_MAX];
    struct oofs_entry e;
    int len = name_in(parent, name, n, 1), err;

    if (len < 0) {
        fuse_reply_err(req, len == -EPERM ? EPERM : len == -ENAMETOOLONG ? ENAMETOOLONG : ENOENT);
        return;
    }
    err = oofs_lookup(&fs.v, (uint32_t)parent, n, (uint16_t)len, &e);
    if (!err && e.kind == OOFS_KIND_FOLDER)
        err = OOFS_EISDIR;
    if (!err)
        GROUP(err, err = drop((uint32_t)parent, n, (uint16_t)len, &e));    /* the orphan folder made with it */
    fuse_reply_err(req, fmap_errno(err));
}

static void op_rmdir(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    uint8_t n[OOFS_NAME_MAX];
    struct oofs_entry e;
    int len = name_in(parent, name, n, 1), err;

    if (len < 0) {
        fuse_reply_err(req, len == -EPERM ? EPERM : len == -ENAMETOOLONG ? ENAMETOOLONG
                                                  : len == -EINVAL ? EINVAL : ENOENT);
        return;
    }
    err = oofs_lookup(&fs.v, (uint32_t)parent, n, (uint16_t)len, &e);
    if (!err && e.kind != OOFS_KIND_FOLDER)
        err = OOFS_ENOTDIR;
    if (!err)
        err = oofs_remove(&fs.v, (uint32_t)parent, n, (uint16_t)len);
    fuse_reply_err(req, fmap_errno(err));
}

/* 1 if folder id is anc or inside it. */
static int inside(uint32_t id, uint32_t anc)
{
    struct oofs_entry e;
    uint32_t steps = 0;

    while (id != OOFS_ID_NONE) {
        if (id == anc)
            return 1;
        if (id == OOFS_ID_ROOT || oofs_get(&fs.v, id, &e) || ++steps > 1000000)
            return 0;
        id = e.parent;
    }
    return 0;
}

static void op_rename(fuse_req_t req, fuse_ino_t parent, const char *name, fuse_ino_t newparent,
                      const char *newname, unsigned int flags)
{
    uint8_t n[OOFS_NAME_MAX], nn[OOFS_NAME_MAX];
    struct oofs_entry src, dst;
    int len, nlen, err, replace;

    if (flags & RENAME_EXCHANGE) {
        fuse_reply_err(req, EINVAL);    /* the design: no exchange */
        return;
    }
    if (flags & ~(unsigned)RENAME_NOREPLACE) {
        fuse_reply_err(req, EINVAL);
        return;
    }
    len = name_in(parent, name, n, 1);
    nlen = name_in(newparent, newname, nn, 1);
    if (len < 0 || nlen < 0) {
        fuse_reply_err(req, len < 0 ? (len == -EILSEQ ? ENOENT : -len) : -nlen);
        return;
    }
    err = oofs_lookup(&fs.v, (uint32_t)parent, n, (uint16_t)len, &src);
    if (err) {
        reply_err(req, err);
        return;
    }
    if (src.kind == OOFS_KIND_FOLDER && inside((uint32_t)newparent, src.id)) {
        fuse_reply_err(req, EINVAL);    /* a folder into itself */
        return;
    }
    err = oofs_lookup(&fs.v, (uint32_t)newparent, nn, (uint16_t)nlen, &dst);
    replace = !err && dst.id != src.id;
    if (replace) {
        /* a plain rename over an entry replaces it, as POSIX asks */
        if (flags & RENAME_NOREPLACE)
            err = OOFS_EEXIST;
        else if (src.kind == OOFS_KIND_FOLDER && dst.kind != OOFS_KIND_FOLDER)
            err = OOFS_ENOTDIR;
        else if (src.kind != OOFS_KIND_FOLDER && dst.kind == OOFS_KIND_FOLDER)
            err = OOFS_EISDIR;
        else if (dst.kind == OOFS_KIND_FOLDER && dst.entries)
            err = OOFS_ENOTEMPTY;
        if (err) {
            reply_err(req, err);
            return;
        }
    } else if (err && err != OOFS_ENOENT) {
        reply_err(req, err);
        return;
    }
    /* the target dropped, the rename and the new name's type as one: a crash leaves the old names or the new */
    GROUP(err, {
        err = replace ? drop((uint32_t)newparent, nn, (uint16_t)nlen, &dst) : 0;
        if (!err)
            err = oofs_rename(&fs.v, (uint32_t)parent, n, (uint16_t)len, (uint32_t)newparent, nn,
                              (uint16_t)nlen);
        if (!err && src.kind == OOFS_KIND_FILE)
            err = oofs_type_renamed(&fs.v, src.id, n, (uint16_t)len);     /* point 42 */
    });
    fuse_reply_err(req, fmap_errno(err));
}

static void op_link(fuse_req_t req, fuse_ino_t ino, fuse_ino_t newparent, const char *newname)
{
    (void)ino;
    (void)newparent;
    (void)newname;
    fuse_reply_err(req, EPERM);         /* no hard links */
}

static void op_symlink(fuse_req_t req, const char *link, fuse_ino_t parent, const char *name)
{
    (void)link;
    (void)parent;
    (void)name;
    fuse_reply_err(req, EPERM);         /* no symbolic links */
}

/* ---- Files ---- */

static void op_open(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    struct oofs_file f;
    int err = oofs_open(&fs.v, (uint32_t)ino, &f);

    if (err) {
        reply_err(req, err);
        return;
    }
    if (open_add(f.id)) {
        fuse_reply_err(req, ENOMEM);
        return;
    }
    fi->keep_cache = 1;                 /* nothing but this driver changes the volume while it is mounted */
    if (fuse_reply_open(req, fi))
        open_drop(f.id);
}

static void op_read(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, struct fuse_file_info *fi)
{
    struct oofs_file f;
    uint32_t got = 0;
    int err;

    (void)fi;
    if (size > READ_MAX)
        size = READ_MAX;
    if (off < 0) {
        fuse_reply_err(req, EINVAL);
        return;
    }
    if ((uint64_t)off >= OOFS_LENGTH_MAX) {
        fuse_reply_buf(req, 0, 0);
        return;
    }
    err = oofs_open(&fs.v, (uint32_t)ino, &f);
    if (!err)
        err = oofs_read(&fs.v, &f, (uint32_t)off, fs.rbuf, (uint32_t)size, &got);
    if (err) {
        reply_err(req, err);
        return;
    }
    fuse_reply_buf(req, (const char *)fs.rbuf, got);
}

static void op_write(fuse_req_t req, fuse_ino_t ino, const char *buf, size_t size, off_t off,
                     struct fuse_file_info *fi)
{
    struct oofs_file f;
    uint32_t done = 0;
    int err;

    (void)fi;
    if (off < 0) {
        fuse_reply_err(req, EINVAL);
        return;
    }
    if ((uint64_t)off >= OOFS_LENGTH_MAX) {
        fuse_reply_err(req, EFBIG);
        return;
    }
    if ((uint64_t)off + size > OOFS_LENGTH_MAX)
        size = (size_t)(OOFS_LENGTH_MAX - (uint64_t)off);   /* what fits; the rest is EFBIG next time */
    err = oofs_open(&fs.v, (uint32_t)ino, &f);
    if (!err)
        err = oofs_write(&fs.v, &f, (uint32_t)off, buf, (uint32_t)size, &done);
    if (err && done == 0) {
        reply_err(req, err);
        return;
    }
    fuse_reply_write(req, done);        /* a short write: the kernel's next one gets the error */
}

static void op_flush(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    (void)ino;
    (void)fi;
    fuse_reply_err(req, 0);             /* every write is already on the image; fsync makes it durable */
}

static void op_fsync(fuse_req_t req, fuse_ino_t ino, int datasync, struct fuse_file_info *fi)
{
    (void)ino;
    (void)datasync;
    (void)fi;
    reply_err(req, oofs_sync(&fs.v));
}

static void op_release(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    struct oofs_entry e;
    uint8_t on[9];
    uint16_t n;

    (void)fi;
    if (open_drop((uint32_t)ino) == 0 && fs.orphans && !oofs_get(&fs.v, (uint32_t)ino, &e)
        && e.parent == fs.orphans) {
        n = orphan_name(e.id, on);
        oofs_remove(&fs.v, fs.orphans, on, n);
    }
    fuse_reply_err(req, 0);
}

static void op_statfs(fuse_req_t req, fuse_ino_t ino)
{
    const struct oofs_hdr *h = &fs.v.hdr;
    struct statvfs s;
    uint32_t ids = 0xFFFFFFFFUL - h->next_id;

    (void)ino;
    memset(&s, 0, sizeof s);
    s.f_bsize = 1u << h->block_shift;
    s.f_frsize = s.f_bsize;
    s.f_blocks = h->total_blocks;
    s.f_bfree = h->free_blocks;
    s.f_bavail = h->free_blocks;
    s.f_ffree = ids < h->free_blocks ? ids : h->free_blocks;
    s.f_files = (fsfilcnt_t)h->file_count + h->folder_count + 1 + s.f_ffree;
    s.f_favail = s.f_ffree;
    s.f_namemax = OOFS_NAME_MAX;
    fuse_reply_statfs(req, &s);
}

/* ---- Extended attributes (README.md, "Extended attributes") ---- */

/* An errno for an extended attribute's call: the library's, but a value too long is E2BIG. */
static int xerrno(int err)
{
    return err == OOFS_EFBIG ? E2BIG : fmap_errno(err);
}

/* Entry e's value of the attribute of kind k (the item tag) in fs.xbuf: its length, or a negative errno (ENODATA
 * when the record has none: a field at none or 0, a missing item). */
static long xvalue(const struct oofs_entry *e, int k, const uint8_t *tag)
{
    char *out = (char *)fs.xbuf;
    uint32_t len = 0, d;
    int err;

    switch (k) {
    case FX_TYPE:
    case FX_CREATOR:
        if (oofs_code_none(k == FX_TYPE ? e->type : e->creator))
            return -ENODATA;
        memcpy(out, k == FX_TYPE ? e->type : e->creator, 4);
        return 4;
    case FX_FLAGS:
        return e->flags ? (long)fmap_flags_text(e->flags, out) : -ENODATA;
    case FX_FINDER:
        for (len = 0; len < 32 && !e->finder[len]; len++)
            ;
        if (len == 32)
            return -ENODATA;
        memcpy(out, e->finder, 32);
        return 32;
    case FX_CRTIME:
        return e->created ? (long)fmap_date_text(e->created, out) : -ENODATA;
    case FX_CHANGE:
        if (e->kind != OOFS_KIND_FOLDER)
            return -ENODATA;
        return snprintf(out, 16, "%lu", (unsigned long)e->change);
    case FX_BACKUP:
        err = oofs_attr_get(&fs.v, e->id, (const uint8_t *)FMAP_BACKUP_TAG, fs.xbuf, 4, &len);
        if (err == OOFS_ENOENT || err == OOFS_ERANGE || (!err && len != 4))
            return -ENODATA;
        if (err)
            return -xerrno(err);
        d = oofs_get32le(fs.xbuf);
        return fmap_date_text(d, out) ? 19 : -ENODATA;
    case FX_ITEM:
        err = oofs_attr_get(&fs.v, e->id, tag, fs.xbuf, OOFS_ATTR_MAX, &len);
        if (err == OOFS_ENOENT)
            return -ENODATA;
        return err ? -xerrno(err) : (long)len;
    default:
        return -ENODATA;
    }
}

static void reply_sized(fuse_req_t req, const char *buf, size_t len, size_t size)
{
    if (size == 0)
        fuse_reply_xattr(req, len);
    else if (size < len)
        fuse_reply_err(req, ERANGE);
    else
        fuse_reply_buf(req, buf, len);
}

static void op_getxattr(fuse_req_t req, fuse_ino_t ino, const char *name, size_t size)
{
    struct oofs_entry e;
    uint8_t tag[4];
    int k = fmap_xattr_name(name, tag), err;
    long n;

    if (k == FX_OTHER_NS) {
        fuse_reply_err(req, ENOTSUP);
        return;
    }
    err = oofs_get(&fs.v, (uint32_t)ino, &e);
    if (err) {
        reply_err(req, err);
        return;
    }
    n = xvalue(&e, k, tag);
    if (n < 0)
        fuse_reply_err(req, (int)-n);
    else
        reply_sized(req, (const char *)fs.xbuf, (size_t)n, size);
}

/* Add name to the list being built: 0, or -ENOMEM. */
static int list_add(char **list, size_t *len, size_t *cap, const char *name)
{
    size_t n = strlen(name) + 1;
    char *p;

    if (*len + n > *cap) {
        *cap = (*cap + n) * 2;
        p = realloc(*list, *cap);
        if (!p)
            return -ENOMEM;
        *list = p;
    }
    memcpy(*list + *len, name, n);
    *len += n;
    return 0;
}

/* The items first, then the fields, the flags last: a program that copies them in this order (cp -a, tar) sets
 * CUSTOM_ICON after ICON and ARCHIVED after every item, which would clear it. user.oofs.change isn't listed: it is
 * the volume's own, never copied. */
static void op_listxattr(fuse_req_t req, fuse_ino_t ino, size_t size)
{
    static const int kinds[5] = { FX_TYPE, FX_CREATOR, FX_FINDER, FX_CRTIME, FX_BACKUP };
    static const char *const names[5] = { "user.oofs.type", "user.oofs.creator", "user.oofs.finder",
                                          "user.oofs.crtime", "user.oofs.backup" };
    struct oofs_entry e;
    char *list = 0, name[24];
    size_t len = 0, cap = 0;
    uint8_t t[4], prev[4];
    uint32_t vlen;
    int err = oofs_get(&fs.v, (uint32_t)ino, &e), i;

    if (err) {
        reply_err(req, err);
        return;
    }
    err = oofs_attr_next(&fs.v, e.id, 0, t, &vlen);
    while (!err) {
        fmap_item_name(t, name);
        if (list_add(&list, &len, &cap, name))
            goto nomem;
        memcpy(prev, t, 4);
        err = oofs_attr_next(&fs.v, e.id, prev, t, &vlen);
    }
    if (err != OOFS_ENOENT) {
        free(list);
        fuse_reply_err(req, xerrno(err));
        return;
    }
    for (i = 0; i < 5; i++)
        if (xvalue(&e, kinds[i], 0) >= 0 && list_add(&list, &len, &cap, names[i]))
            goto nomem;
    if (e.flags && list_add(&list, &len, &cap, "user.oofs.flags"))
        goto nomem;
    if (len > 65536) {
        free(list);
        fuse_reply_err(req, E2BIG);     /* past Linux's XATTR_LIST_MAX */
        return;
    }
    reply_sized(req, list, len, size);
    free(list);
    return;
nomem:
    free(list);
    fuse_reply_err(req, ENOMEM);
}

/* Set (value, size) or, with value 0, remove the attribute of kind k: 0 or an errno. */
static int xchange(struct oofs_entry *e, int k, const uint8_t *tag, const char *value, size_t size)
{
    uint8_t code[4], b[4];
    uint16_t flags;
    uint32_t d = 0;
    int r;

    switch (k) {
    case FX_TYPE:
    case FX_CREATOR:
        r = fmap_code_parse(value ? value : "", value ? size : 0, code);
        if (r)
            return -r;
        memcpy(k == FX_TYPE ? e->type : e->creator, code, 4);
        return xerrno(oofs_set(&fs.v, e->id, k == FX_TYPE ? OOFS_SET_TYPE : OOFS_SET_CREATOR, e));
    case FX_FLAGS:
        r = fmap_flags_parse(value ? value : "", value ? size : 0, &flags);
        if (r)
            return -r;
        e->flags = flags;
        return xerrno(oofs_set(&fs.v, e->id, OOFS_SET_FLAGS, e));
    case FX_FINDER:
        if (size > 32)
            return E2BIG;
        memset(e->finder, 0, 32);
        if (value)
            memcpy(e->finder, value, size);
        return xerrno(oofs_set(&fs.v, e->id, OOFS_SET_FINDER, e));
    case FX_CRTIME:
        if (value && (r = fmap_date_parse(value, size, &d)) != 0)
            return -r;
        e->created = d;
        return xerrno(oofs_set(&fs.v, e->id, OOFS_SET_CREATED, e));
    case FX_BACKUP:
        if (!value)
            return xerrno(oofs_attr_remove(&fs.v, e->id, (const uint8_t *)FMAP_BACKUP_TAG));
        r = fmap_date_parse(value, size, &d);
        if (r)
            return -r;
        oofs_put32le(b, d);
        return xerrno(oofs_attr_set(&fs.v, e->id, (const uint8_t *)FMAP_BACKUP_TAG, b, 4));
    case FX_ITEM:
        if (!value)
            return xerrno(oofs_attr_remove(&fs.v, e->id, tag));
        if (size > OOFS_ATTR_MAX)
            return E2BIG;
        return xerrno(oofs_attr_set(&fs.v, e->id, tag, value, (uint32_t)size));
    default:
        return ENOTSUP;
    }
}

static void op_setxattr(fuse_req_t req, fuse_ino_t ino, const char *name, const char *value, size_t size,
                        int flags)
{
    struct oofs_entry e;
    uint8_t tag[4];
    int k = fmap_xattr_name(name, tag), err;
    long have;

    if (k == FX_OTHER_NS || k == FX_USER_OTHER) {
        fuse_reply_err(req, ENOTSUP);   /* not the volume's to keep */
        return;
    }
    if (k == FX_BAD_ITEM) {
        fuse_reply_err(req, EINVAL);    /* an item's tag is 1-4 printable ASCII characters, the first not a space */
        return;
    }
    if (k == FX_CHANGE) {
        fuse_reply_err(req, EPERM);     /* the volume's own: read only */
        return;
    }
    if (fs.ro) {
        fuse_reply_err(req, EROFS);
        return;
    }
    err = oofs_get(&fs.v, (uint32_t)ino, &e);
    if (err) {
        reply_err(req, err);
        return;
    }
    if (flags & (XATTR_CREATE | XATTR_REPLACE)) {
        have = xvalue(&e, k, tag);
        if (have < 0 && have != -ENODATA) {
            fuse_reply_err(req, (int)-have);
            return;
        }
        if ((flags & XATTR_CREATE) && have >= 0) {
            fuse_reply_err(req, EEXIST);
            return;
        }
        if ((flags & XATTR_REPLACE) && have < 0) {
            fuse_reply_err(req, ENODATA);
            return;
        }
    }
    fuse_reply_err(req, xchange(&e, k, tag, value ? value : "", size));
}

static void op_removexattr(fuse_req_t req, fuse_ino_t ino, const char *name)
{
    struct oofs_entry e;
    uint8_t tag[4];
    int k = fmap_xattr_name(name, tag), err;
    long have;

    if (k == FX_OTHER_NS) {
        fuse_reply_err(req, ENOTSUP);
        return;
    }
    if (k == FX_USER_OTHER || k == FX_BAD_ITEM) {
        fuse_reply_err(req, ENODATA);
        return;
    }
    if (k == FX_CHANGE) {
        fuse_reply_err(req, EPERM);
        return;
    }
    if (fs.ro) {
        fuse_reply_err(req, EROFS);
        return;
    }
    err = oofs_get(&fs.v, (uint32_t)ino, &e);
    if (err) {
        reply_err(req, err);
        return;
    }
    have = xvalue(&e, k, tag);
    if (have < 0) {
        fuse_reply_err(req, (int)-have);
        return;
    }
    fuse_reply_err(req, xchange(&e, k, tag, 0, 0));
}

static void op_init(void *userdata, struct fuse_conn_info *conn)
{
    (void)userdata;
    /* no writeback cache: each write reaches the volume in order, and its errors reach the writer */
    conn->want &= ~(unsigned)FUSE_CAP_WRITEBACK_CACHE;
    conn->want &= ~(unsigned)FUSE_CAP_ATOMIC_O_TRUNC;
}

static void op_destroy(void *userdata)
{
    int err;

    (void)userdata;
    if (fs.ro)
        return;
    err = orphans_clear();
    if (err)
        fprintf(stderr, "oofs-fuse: %s: the orphan folder: %s\n", fs.image, oofs_strerror(err));
}

static const struct fuse_lowlevel_ops ops = {
    .init = op_init,
    .destroy = op_destroy,
    .lookup = op_lookup,
    .forget = op_forget,
    .getattr = op_getattr,
    .setattr = op_setattr,
    .mknod = op_mknod,
    .mkdir = op_mkdir,
    .unlink = op_unlink,
    .rmdir = op_rmdir,
    .symlink = op_symlink,
    .rename = op_rename,
    .link = op_link,
    .open = op_open,
    .read = op_read,
    .write = op_write,
    .flush = op_flush,
    .release = op_release,
    .fsync = op_fsync,
    .opendir = op_opendir,
    .readdir = op_readdir,
    .releasedir = op_releasedir,
    .fsyncdir = op_fsync,
    .statfs = op_statfs,
    .setxattr = op_setxattr,
    .getxattr = op_getxattr,
    .listxattr = op_listxattr,
    .removexattr = op_removexattr,
    .create = op_create,
};

/* ---- The command line ---- */

struct conf {
    char *image;
    unsigned uid, gid, umask_bits;
    int has_uid, has_gid, has_umask, noatime, ro;
};

enum { KEY_RO, KEY_HELP, KEY_VERSION };

#define OPT(t, p) { t, offsetof(struct conf, p), 1 }
static const struct fuse_opt opts[] = {
    { "uid=%u", offsetof(struct conf, uid), 0 },
    { "gid=%u", offsetof(struct conf, gid), 0 },
    { "umask=%o", offsetof(struct conf, umask_bits), 0 },
    OPT("uid=", has_uid),
    OPT("gid=", has_gid),
    OPT("umask=", has_umask),
    OPT("noatime", noatime),
    FUSE_OPT_KEY("ro", KEY_RO),
    FUSE_OPT_KEY("-h", KEY_HELP),
    FUSE_OPT_KEY("--help", KEY_HELP),
    FUSE_OPT_KEY("-V", KEY_VERSION),
    FUSE_OPT_KEY("--version", KEY_VERSION),
    FUSE_OPT_END
};

static void usage(void)
{
    printf("usage: oofs-fuse [options] image mountpoint\n"
           "\n"
           "  -f              stay in the foreground\n"
           "  -d              debug: libfuse's trace (and -f)\n"
           "  -s              one thread (always: the driver is single-threaded)\n"
           "  -o uid=N        the owner every file shows (default: the user mounting)\n"
           "  -o gid=N        the group (default: the user's)\n"
           "  -o umask=OOO    the permission bits taken away, octal (default: the process's umask)\n"
           "  -o noatime      never write a file's access date\n"
           "  -o ro           read-only\n"
           "\n"
           "SOURCE_DATE_EPOCH, if set: the clock, fixed, as seconds since 1970, UTC.\n"
           "Unmount with fusermount3 -u mountpoint. The image is locked while mounted.\n");
}

static int opt_proc(void *data, const char *arg, int key, struct fuse_args *outargs)
{
    struct conf *c = data;

    (void)outargs;
    switch (key) {
    case FUSE_OPT_KEY_NONOPT:
        if (!c->image) {
            c->image = strdup(arg);
            return 0;
        }
        return 1;                       /* the mount point, for fuse_parse_cmdline */
    case KEY_RO:
        c->ro = 1;
        return 1;                       /* and the kernel's ro */
    case KEY_HELP:
        usage();
        exit(0);
    case KEY_VERSION:
        printf("oofs-fuse: OOFS format version %d, libfuse %s\n", OOFS_VERSION, fuse_pkgversion());
        exit(0);
    default:
        return 1;
    }
}

int main(int argc, char **argv)
{
    struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
    struct fuse_cmdline_opts co;
    struct fuse_session *se;
    struct conf c;
    char fsname[64 + PATH_MAX];
    mode_t um;
    int err, ret = 1;

    memset(&c, 0, sizeof c);
    if (fuse_opt_parse(&args, &c, opts, opt_proc) == -1)
        return 16;
    if (fuse_parse_cmdline(&args, &co) != 0)
        return 16;
    if (!c.image || !co.mountpoint) {
        usage();
        return 16;
    }
    um = umask(0);
    umask(um);
    fs.image = c.image;
    fs.uid = c.has_uid ? (uid_t)c.uid : getuid();
    fs.gid = c.has_gid ? (gid_t)c.gid : getgid();
    fs.umask_bits = (c.has_umask ? (mode_t)c.umask_bits : um) & 0777;
    fs.ro = c.ro;
    fs.noatime = c.noatime;

    if (oofs_filedev_open(&fs.dev, c.image, fs.ro)) {
        fprintf(stderr, "oofs-fuse: %s: %s\n", c.image, strerror(errno));
        return 8;
    }
    if (oofs_filedev_lock(&fs.dev, !fs.ro)) {
        fprintf(stderr, "oofs-fuse: %s: in use (mounted, or being checked)\n", c.image);
        return 8;
    }
    fs.nodes = malloc(OOFS_NODE_BUFS * OOFS_NODE_MAX);
    fs.rbuf = malloc(READ_MAX);
    fs.xbuf = malloc(OOFS_ATTR_MAX);
    if (!fs.nodes || !fs.rbuf || !fs.xbuf)
        return 8;
    fs.clk.fixed = 0;
    if (oofs_hostclock_env(&fs.clk)) {
        fprintf(stderr, "oofs-fuse: bad SOURCE_DATE_EPOCH %s (seconds since 1970, UTC, 1980-2107)\n",
                getenv("SOURCE_DATE_EPOCH"));
        return 8;
    }
    oofs_init(&fs.v, &fs.dev.dev, oofs_hostclock, &fs.clk, fs.nodes, OOFS_NODE_MAX);
    memcpy(fs.v.writer, "OOFL", 4);
    err = oofs_mount(&fs.v, (uint8_t)((fs.ro ? OOFS_MOUNT_RDONLY : 0) | (fs.noatime ? OOFS_MOUNT_NOATIME : 0)));
    if (err == OOFS_EVERSION) {
        fprintf(stderr, "oofs-fuse: %s: OOFS format version %u; this reads version %d only%s\n", c.image,
                (unsigned)fs.v.hdr.version, OOFS_VERSION, fs.v.hdr.version == 0
                ? " (version 0 was the draft before the format froze: make the volume again)" : "");
        return 8;
    }
    if (err) {
        fprintf(stderr, "oofs-fuse: %s: %s%s\n", c.image, oofs_strerror(err),
                err == OOFS_EDAMAGED ? " (run fsck.oofs)" : err == OOFS_EROFS ? " (mount it with -o ro)" : "");
        return 8;
    }
    if (fs.v.was_unclean && !fs.ro && !fs.v.log_lim) {
        /* without an intent log nothing says the bitmap matches the records after a crash (point 50) */
        fprintf(stderr, "oofs-fuse: %s: not unmounted cleanly, and it has no intent log: run fsck.oofs -y first, "
                "or mount it with -o ro\n", c.image);
        oofs_unmount(&fs.v);
        return 8;
    }
    if (fs.v.was_unclean)
        fprintf(stderr, "oofs-fuse: %s: not unmounted cleanly; %lu transactions %s from the intent log%s\n",
                c.image, (unsigned long)fs.v.log_replayed, fs.ro ? "read through" : "replayed",
                fs.ro ? "" : ", the free count taken again from the bitmap");
    if (!fs.ro) {
        err = orphans_clear();
        if (err) {
            fprintf(stderr, "oofs-fuse: %s: the orphan folder: %s\n", c.image, oofs_strerror(err));
            oofs_unmount(&fs.v);
            return 8;
        }
    }

    snprintf(fsname, sizeof fsname, "-ofsname=%s,subtype=oofs,default_permissions", c.image);
    if (fuse_opt_add_arg(&args, fsname))
        goto out;
    se = fuse_session_new(&args, &ops, sizeof ops, 0);
    if (!se)
        goto out;
    if (fuse_set_signal_handlers(se) != 0)
        goto out_se;
    if (fuse_session_mount(se, co.mountpoint) != 0)
        goto out_sig;
    fuse_daemonize(co.foreground);
    ret = fuse_session_loop(se) ? 1 : 0;     /* one thread, always */
    fuse_session_unmount(se);
out_sig:
    fuse_remove_signal_handlers(se);
out_se:
    fuse_session_destroy(se);
out:
    err = oofs_unmount(&fs.v);
    if (err) {
        fprintf(stderr, "oofs-fuse: %s: unmount: %s\n", c.image, oofs_strerror(err));
        ret = 1;
    }
    oofs_filedev_close(&fs.dev);
    free(co.mountpoint);
    fuse_opt_free_args(&args);
    return ret;
}
