/* vol.c: the oofs command's paths and changes on a volume (tool.h). Names are UTF-8 on the command line and
 * Latin-1 on the volume, turned by oofs-fuse's own mapping (fuse/fmap.c), so the two agree on every name. */
#define _POSIX_C_SOURCE 200809L
#include <string.h>
#include "tool.h"
#include "fmap.h"

int tool_name_in(const char *s, uint8_t *name)
{
    int n = fmap_name_in(s, strlen(s), name);

    return n < 0 ? OOFS_ENAME : n;
}

void tool_name_out(const uint8_t *name, uint16_t len, char *out)
{
    fmap_name_out(name, (uint8_t)len, out);
}

void tool_entry_name(const struct oofs *v, const struct oofs_entry *e, char *out)
{
    if (e->id == OOFS_ID_ROOT)
        fmap_name_out(v->hdr.name, v->hdr.name_length, out);
    else
        fmap_name_out(e->name, e->name_length, out);
}

/* The next component of path from *p: its bytes in comp (NUL-terminated), 0 at the end. */
static size_t component(const char **p, char *comp, size_t cap)
{
    const char *s = *p, *t;
    size_t n;

    while (*s == '/')
        s++;
    for (t = s; *t && *t != '/'; t++)
        ;
    n = (size_t)(t - s);
    *p = t;
    if (n >= cap)
        n = cap - 1;                    /* too long for any name: fmap_name_in refuses what is left */
    memcpy(comp, s, n);
    comp[n] = 0;
    return (size_t)(t - s);
}

int tool_resolve(struct oofs *v, const char *path, struct oofs_entry *e)
{
    char comp[OOFS_NAME_MAX * 2 + 2];
    uint8_t name[OOFS_NAME_MAX];
    size_t n;
    int len, err;

    if (*path == ':')
        path++;
    err = oofs_get(v, OOFS_ID_ROOT, e);
    while (!err && (n = component(&path, comp, sizeof comp)) != 0) {
        if (!strcmp(comp, "."))
            continue;
        if (!strcmp(comp, "..")) {
            if (e->id != OOFS_ID_ROOT)
                err = oofs_get(v, e->parent, e);
            continue;
        }
        if (e->kind != OOFS_KIND_FOLDER)
            return OOFS_ENOTDIR;
        len = n > OOFS_NAME_MAX * 2 ? OOFS_ENAME : tool_name_in(comp, name);
        if (len < 0)
            return len;
        err = oofs_lookup(v, e->id, name, (uint16_t)len, e);
    }
    return err;
}

int tool_split(struct oofs *v, const char *path, struct oofs_entry *parent, uint8_t *name, uint16_t *len)
{
    char head[4096];
    size_t n, k;
    int r;

    if (*path == ':')
        path++;
    n = strlen(path);
    while (n > 0 && path[n - 1] == '/')
        n--;
    for (k = n; k > 0 && path[k - 1] != '/'; k--)
        ;
    if (k == n || n - k > OOFS_NAME_MAX * 2 || k >= sizeof head)
        return OOFS_EINVAL;
    {
        char last[OOFS_NAME_MAX * 2 + 1];
        memcpy(last, path + k, n - k);
        last[n - k] = 0;
        if (!strcmp(last, ".") || !strcmp(last, ".."))
            return OOFS_EINVAL;
        r = tool_name_in(last, name);
    }
    if (r < 0)
        return r;
    *len = (uint16_t)r;
    memcpy(head, path, k);
    head[k] = 0;
    r = tool_resolve(v, head, parent);
    if (r)
        return r;
    return parent->kind == OOFS_KIND_FOLDER ? OOFS_OK : OOFS_ENOTDIR;
}

int tool_create(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len, uint16_t kind, int typed,
                struct oofs_entry *e)
{
    int err = OOFS_OK, try_;

    /* a group that met a full intent log is tried once more, on the log the library emptied for it */
    for (try_ = 0; try_ < 2; try_++) {
        oofs_begin(v);
        err = oofs_create(v, parent, name, len, kind, e);
        if (!err && typed && kind == OOFS_KIND_FILE)
            err = oofs_type_arrived(v, e->id);
        err = oofs_end(v, err);
        if (err != OOFS_EAGAIN)
            break;
    }
    if (err == OOFS_EAGAIN)
        err = OOFS_ENOSPC;
    return err ? err : oofs_get(v, e->id, e);
}

int tool_rmtree(struct oofs *v, uint32_t parent, const uint8_t *name, uint16_t len)
{
    struct oofs_entry e, c;
    int err = oofs_lookup(v, parent, name, len, &e);

    if (err)
        return err;
    if (e.kind == OOFS_KIND_FOLDER)
        while ((err = oofs_readdir(v, e.id, 0, &c)) == OOFS_OK) {
            err = tool_rmtree(v, e.id, c.name, c.name_length);
            if (err)
                return err;
        }
    if (err && err != OOFS_ENOENT)
        return err;
    return oofs_remove(v, parent, name, len);
}

int tool_inside(struct oofs *v, uint32_t id, uint32_t anc)
{
    struct oofs_entry e;
    uint32_t steps = 0;

    while (id != anc) {
        if (id == OOFS_ID_ROOT || oofs_get(v, id, &e) || ++steps > 100000)
            return 0;
        id = e.parent;
    }
    return 1;
}
