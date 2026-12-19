/* oofs: OOFS's command set, for an image or a device without FUSE (F7): list, copy both ways and within, show and
 * set a file's metadata, make and remove, pack and unpack OO-Single files (spec/single.md), and check or make a
 * bundle. Through liboofs's interface alone, as oofs-fuse is, with its mapping of names (fuse/fmap.c).
 *
 *   oofs image command [arguments]       (oofs -h for the commands)
 *
 * A path on the volume is from its root, '/' between names, in UTF-8. Where a command takes paths on both the host
 * and the volume (cp), the volume's start with ':' (:docs/readme.txt); elsewhere the ':' may be left off. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "oofs.h"
#include "oofs_host.h"
#include "fmap.h"
#include "tool.h"

#define EX_OK       0
#define EX_FAIL     1               /* the command failed */
#define EX_USAGE    2
#define EX_PROBLEMS 4               /* bundle: problems found */

static struct oofs v;
static struct oofs_filedev dev;
static struct oofs_hostclock clk;
static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static const char *image;
static int mounted;
static uint8_t *chunk;

static void usage(void)
{
    fprintf(stderr,
            "usage: oofs image command [arguments]\n"
            "  ls [-l] [path]               a folder's entries (the root's by default), or a file's line\n"
            "  info [-x] path               type, creator, flags, dates, Finder info and items (-x: their bytes)\n"
            "  cp [-r] [-f] from to         copy a file between the host and the volume, or within it, where\n"
            "                               the volume's paths start with ':'. -r copies a folder and all in it;\n"
            "                               -f replaces a file there. Within the volume, the metadata goes too\n"
            "  mkdir [-p] path              make a folder (-p: and the folders above it)\n"
            "  rm [-r] [-f] path            remove a file or an empty folder (-r: a folder and all in it;\n"
            "                               -f: a LOCKED one too)\n"
            "  settype path TYPE [CREATOR]  set the type, and the creator (1-4 characters; none for none)\n"
            "  flags path [+|-]FLAG...      set (+) or clear (-) flags: locked hidden system bundle customicon\n"
            "                               archived\n"
            "  pack [-f] path host-file     pack a file or folder (a bundle too) as an OO-Single file (.oos)\n"
            "  unpack host-file path        unpack one: into path if it is a folder, else as path\n"
            "  bundle [-m [-t TYPE]] path   check a bundle: its flag, type, creator and INFO manifest; -m makes the\n"
            "                               folder one first (BUNDLE, the type APPL or TYPE, INFO's creator)\n"
            "SOURCE_DATE_EPOCH, if set: the time dates are stamped with, as seconds since 1970, UTC\n"
            "exit: 0 done, 1 failed, 2 usage, 4 bundle: problems found\n");
    exit(EX_USAGE);
}

static void close_vol(void)
{
    int err;

    if (mounted) {
        err = oofs_unmount(&v);
        if (err)
            fprintf(stderr, "oofs: %s: unmount: %s\n", image, oofs_strerror(err));
        oofs_filedev_close(&dev);
        mounted = 0;
    }
}

#if defined(__GNUC__)
static int die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#endif
/* An error: the message, the volume unmounted, exit 1. */
static int die(const char *fmt, ...)
{
    va_list ap;

    fputs("oofs: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    close_vol();
    exit(EX_FAIL);
}

static void open_vol(int rw)
{
    int err;

    if (oofs_filedev_open(&dev, image, !rw) < 0)
        die("%s: %s", image, strerror(errno));
    if (oofs_filedev_lock(&dev, rw)) {
        oofs_filedev_close(&dev);
        die("%s: in use (mounted by oofs-fuse?)", image);
    }
    oofs_init(&v, &dev.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memcpy(v.writer, "OOFL", 4);
    err = oofs_mount(&v, (uint8_t)(OOFS_MOUNT_NOATIME | (rw ? 0 : OOFS_MOUNT_RDONLY)));
    if (err == OOFS_EVERSION) {
        oofs_filedev_close(&dev);
        die("%s: OOFS format version %u; this reads version %d only%s", image, (unsigned)v.hdr.version, OOFS_VERSION,
            v.hdr.version == 0 ? " (version 0 was the draft before the format froze: make the volume again)" : "");
    }
    if (err) {
        oofs_filedev_close(&dev);
        die("%s: %s%s", image, oofs_strerror(err),
            err == OOFS_EDAMAGED ? " (run fsck.oofs)" : err == OOFS_EROFS ? " (locked: read-only)" : "");
    }
    if (rw && v.was_unclean && !v.log_lim) {
        oofs_unmount(&v);
        oofs_filedev_close(&dev);
        die("%s: not unmounted cleanly, and it has no intent log: run fsck.oofs -y first", image);
    }
    mounted = 1;
}

static const char *vpath(const char *p)
{
    return *p == ':' ? p + 1 : p;
}

/* The entry at a volume path, or exit with the reason. */
static void must(const char *path, struct oofs_entry *e)
{
    int err = tool_resolve(&v, path, e);

    if (err)
        die("%s: %s", vpath(path), err == OOFS_ENAME ? "not a name a volume can hold" : oofs_strerror(err));
}

/* ---- ls and info ---- */

static void code_text(const uint8_t *c, char *out)
{
    int i;

    if (oofs_code_none(c)) {
        strcpy(out, "-   ");
        return;
    }
    for (i = 0; i < 4; i++)
        out[i] = c[i] >= 0x20 && c[i] <= 0x7E ? (char)c[i] : '?';
    out[4] = 0;
}

static void ls_line(const struct oofs_entry *e, int lng)
{
    static const char letters[] = "LHSBIA";
    char name[OOFS_NAME_MAX * 2 + 1], t[5], c[5], fl[7], date[20];
    int i;

    tool_entry_name(&v, e, name);
    if (!lng) {
        printf("%s%s\n", name, e->kind == OOFS_KIND_FOLDER ? "/" : "");
        return;
    }
    code_text(e->type, t);
    code_text(e->creator, c);
    for (i = 0; i < 6; i++)
        fl[i] = e->flags & (1u << i) ? letters[i] : '-';
    fl[6] = 0;
    if (!fmap_date_text(e->modified, date))
        strcpy(date, "-");
    printf("%s %s %s %10lu %-19s %s%s\n", t, c, fl,
           (unsigned long)(e->kind == OOFS_KIND_FOLDER ? e->entries : e->data_length), date, name,
           e->kind == OOFS_KIND_FOLDER ? "/" : "");
}

static int cmd_ls(int argc, char **argv)
{
    struct oofs_entry e, c;
    int opt, lng = 0, err;

    while ((opt = getopt(argc, argv, "l")) != -1) {
        if (opt != 'l')
            usage();
        lng = 1;
    }
    if (argc - optind > 1)
        usage();
    open_vol(0);
    must(optind < argc ? argv[optind] : "/", &e);
    if (e.kind == OOFS_KIND_FILE) {
        ls_line(&e, lng);
        return EX_OK;
    }
    for (err = oofs_readdir(&v, e.id, 0, &c); !err; err = oofs_readdir(&v, e.id, &c, &c))
        ls_line(&c, lng);
    if (err != OOFS_ENOENT)
        die("%s: %s", argv[optind], oofs_strerror(err));
    return EX_OK;
}

static void hex(const uint8_t *b, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        printf("%02x", b[i]);
}

/* A code as info shows it: quoted, its trailing spaces inside; "none". */
static void code_line(const char *what, const uint8_t *c)
{
    char t[5];

    if (oofs_code_none(c)) {
        printf("%-9s none\n", what);
        return;
    }
    code_text(c, t);
    printf("%-9s '%s'\n", what, t);
}

static void date_line(const char *what, uint32_t d)
{
    char date[20];

    printf("%-9s %s\n", what, fmap_date_text(d, date) ? date : "none");
}

static int cmd_info(int argc, char **argv)
{
    struct oofs_entry e;
    char name[OOFS_NAME_MAX * 2 + 1], fl[64];
    uint8_t tag[4], prev[4], *val = 0;
    uint32_t len, n = 0, d;
    int opt, x = 0, err, i;

    while ((opt = getopt(argc, argv, "x")) != -1) {
        if (opt != 'x')
            usage();
        x = 1;
    }
    if (argc - optind != 1)
        usage();
    open_vol(0);
    must(argv[optind], &e);
    tool_entry_name(&v, &e, name);
    printf("%-9s %s\n", "name", name);
    printf("%-9s %s\n", "kind", e.kind == OOFS_KIND_FOLDER ? "folder" : "file");
    printf("%-9s %lu\n", "id", (unsigned long)e.id);
    code_line("type", e.type);
    code_line("creator", e.creator);
    printf("%-9s %s\n", "flags", fmap_flags_text(e.flags, fl) ? fl : "none");
    date_line("created", e.created);
    date_line("modified", e.modified);
    date_line("accessed", e.accessed);
    if (!oofs_attr_get(&v, e.id, (const uint8_t *)FMAP_BACKUP_TAG, tag, 4, &len) && len == 4) {
        d = oofs_get32le(tag);
        date_line("backup", d);
    }
    for (i = 0; i < 32 && !e.finder[i]; i++)
        ;
    printf("%-9s ", "finder");
    if (i == 32)
        printf("none");
    else
        hex(e.finder, 32);
    putchar('\n');
    if (e.kind == OOFS_KIND_FILE)
        printf("%-9s %lu\n", "length", (unsigned long)e.data_length);
    else
        printf("%-9s %lu\n%-9s %lu\n", "entries", (unsigned long)e.entries, "change", (unsigned long)e.change);
    for (err = oofs_attr_next(&v, e.id, 0, tag, &len); !err; err = oofs_attr_next(&v, e.id, prev, tag, &len))
        n++, memcpy(prev, tag, 4);
    if (err != OOFS_ENOENT)
        die("%s: its attribute stream: %s", name, oofs_strerror(err));
    printf("%-9s %lu\n", "items", (unsigned long)n);
    if (x)
        val = malloc(OOFS_ATTR_MAX);
    for (err = oofs_attr_next(&v, e.id, 0, tag, &len); !err; err = oofs_attr_next(&v, e.id, prev, tag, &len)) {
        char t[5];
        code_text(tag, t);
        printf("%-9s '%s' %lu\n", "item", t, (unsigned long)len);
        if (x && val && !oofs_attr_get(&v, e.id, tag, val, OOFS_ATTR_MAX, &len)) {
            printf("%-9s ", "");
            hex(val, len);
            putchar('\n');
        }
        memcpy(prev, tag, 4);
    }
    free(val);
    return EX_OK;
}

/* ---- making and removing ---- */

static int locked(const struct oofs_entry *e)
{
    return (e->flags & OOFS_FL_LOCKED) != 0;
}

static int cmd_mkdir(int argc, char **argv)
{
    struct oofs_entry p, e;
    uint8_t name[OOFS_NAME_MAX];
    uint16_t len;
    int opt, parents = 0, err;

    while ((opt = getopt(argc, argv, "p")) != -1) {
        if (opt != 'p')
            usage();
        parents = 1;
    }
    if (argc - optind != 1)
        usage();
    open_vol(1);
    if (parents) {
        /* each component in turn: made if it isn't there */
        char *path = strdup(vpath(argv[optind])), *s;
        for (s = path; s && *s; ) {
            char *slash = strchr(s + (*s == '/'), '/'), keep = 0;
            if (slash) {
                keep = *slash;
                *slash = 0;
            }
            err = tool_resolve(&v, path, &e);
            if (err == OOFS_ENOENT) {
                err = tool_split(&v, path, &p, name, &len);
                if (!err)
                    err = tool_create(&v, p.id, name, len, OOFS_KIND_FOLDER, 0, &e);
            }
            if (!err && e.kind != OOFS_KIND_FOLDER)
                err = OOFS_ENOTDIR;
            if (err && err != OOFS_EINVAL)
                die("%s: %s", path, err == OOFS_ENAME ? "not a name a volume can hold" : oofs_strerror(err));
            if (!slash)
                break;
            *slash = keep;
            s = slash + 1;
        }
        free(path);
        return EX_OK;
    }
    err = tool_split(&v, argv[optind], &p, name, &len);
    if (!err)
        err = tool_create(&v, p.id, name, len, OOFS_KIND_FOLDER, 0, &e);
    if (err)
        die("%s: %s", vpath(argv[optind]), err == OOFS_ENAME ? "not a name a volume can hold" : oofs_strerror(err));
    return EX_OK;
}

static int cmd_rm(int argc, char **argv)
{
    struct oofs_entry e, p;
    int opt, rec = 0, force = 0, err;

    while ((opt = getopt(argc, argv, "rf")) != -1) {
        if (opt == 'r')
            rec = 1;
        else if (opt == 'f')
            force = 1;
        else
            usage();
    }
    if (argc - optind != 1)
        usage();
    open_vol(1);
    must(argv[optind], &e);
    if (e.id == OOFS_ID_ROOT)
        die("%s: the root folder", vpath(argv[optind]));
    if (locked(&e) && !force)
        die("%s: locked (oofs flags PATH -locked, or rm -f)", vpath(argv[optind]));
    err = oofs_get(&v, e.parent, &p);
    if (!err)
        err = rec ? tool_rmtree(&v, e.parent, e.name, e.name_length)
                  : oofs_remove(&v, e.parent, e.name, e.name_length);
    if (err)
        die("%s: %s%s", vpath(argv[optind]), oofs_strerror(err), err == OOFS_ENOTEMPTY ? " (rm -r)" : "");
    return EX_OK;
}

/* ---- metadata ---- */

static int code_arg(const char *s, uint8_t *code, const char *what)
{
    if (!strcmp(s, "none")) {
        memset(code, 0, 4);
        return 0;
    }
    if (fmap_code_parse(s, strlen(s), code))
        die("%s %s: 1-4 characters, or none", what, s);
    return 0;
}

static void warn_code(const uint8_t *code, int kind, const char *what)
{
    const char *why = oofs_code_none(code) ? 0 : bundle_code_problem(code, kind);
    char t[5];

    if (why) {
        code_text(code, t);
        fprintf(stderr, "oofs: warning: %s '%s' %s\n", what, t, why);
    }
}

static int cmd_settype(int argc, char **argv)
{
    struct oofs_entry e;
    uint8_t which = OOFS_SET_TYPE;
    int err;

    if (argc < 3 || argc > 4)
        usage();
    open_vol(1);
    must(argv[1], &e);
    if (locked(&e))
        die("%s: locked (oofs flags PATH -locked)", vpath(argv[1]));
    code_arg(argv[2], e.type, "type");
    warn_code(e.type, 't', "type");
    if (argc == 4) {
        code_arg(argv[3], e.creator, "creator");
        warn_code(e.creator, 'c', "creator");
        which |= OOFS_SET_CREATOR;
    }
    err = oofs_set(&v, e.id, which, &e);
    if (err)
        die("%s: %s", vpath(argv[1]), oofs_strerror(err));
    return EX_OK;
}

static int cmd_flags(int argc, char **argv)
{
    struct oofs_entry e;
    uint16_t f;
    char fl[64];
    int i, err;

    if (argc < 2)
        usage();
    open_vol(argc > 2);
    must(argv[1], &e);
    if (argc == 2) {
        printf("%s\n", fmap_flags_text(e.flags, fl) ? fl : "none");
        return EX_OK;
    }
    for (i = 2; i < argc; i++) {
        const char *w = argv[i] + (argv[i][0] == '+' || argv[i][0] == '-');
        if (!*w || strchr(w, ',') || fmap_flags_parse(w, strlen(w), &f))
            die("%s: not a flag (locked hidden system bundle customicon archived)", argv[i]);
        if (argv[i][0] == '-')
            e.flags = (uint16_t)(e.flags & ~f);
        else
            e.flags = (uint16_t)(e.flags | f);
    }
    err = oofs_set(&v, e.id, OOFS_SET_FLAGS, &e);
    if (err)
        die("%s: %s%s", vpath(argv[1]), oofs_strerror(err),
            err == OOFS_EINVAL ? " (bundle is a folder's only; customicon needs an ICON item)" : "");
    return EX_OK;
}

/* ---- OO-Single files on the host ---- */

static int fd_put(void *user, const void *buf, uint32_t n)
{
    int fd = *(int *)user;
    const uint8_t *p = buf;
    ssize_t w;

    while (n) {
        w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return OOFS_EIO;
        p += w;
        n -= (uint32_t)w;
    }
    return OOFS_OK;
}

static int fd_get(void *user, uint64_t off, void *buf, uint32_t n)
{
    int fd = *(int *)user;
    uint8_t *p = buf;
    ssize_t r;

    while (n) {
        r = pread(fd, p, n, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return OOFS_EIO;
        p += r;
        off += (uint64_t)r;
        n -= (uint32_t)r;
    }
    return OOFS_OK;
}

static int cmd_pack(int argc, char **argv)
{
    struct oofs_entry e;
    struct osg_out out;
    char why[600];
    int opt, force = 0, fd, err;

    while ((opt = getopt(argc, argv, "f")) != -1) {
        if (opt != 'f')
            usage();
        force = 1;
    }
    if (argc - optind != 2)
        usage();
    open_vol(0);
    must(argv[optind], &e);
    fd = open(argv[optind + 1], O_WRONLY | O_CREAT | (force ? O_TRUNC : O_EXCL), 0666);
    if (fd < 0)
        die("%s: %s%s", argv[optind + 1], strerror(errno), errno == EEXIST ? " (pack -f replaces it)" : "");
    out.put = fd_put;
    out.user = &fd;
    err = osg_pack(&v, &e, &out, why, sizeof why);
    if (close(fd) < 0 && !err) {
        err = OOFS_EIO;
        snprintf(why, sizeof why, "%s: %s", argv[optind + 1], strerror(errno));
    }
    if (err) {
        unlink(argv[optind + 1]);
        die("pack %s: %s", vpath(argv[optind]), why);
    }
    return EX_OK;
}

/* Where something named name (Latin-1) goes for the destination path to: into it if it is a folder, else as it.
 * *have: 1 and the entry there in old, if one is. */
static void dest(const char *to, const uint8_t *sname, uint16_t slen, uint32_t *parent, uint8_t *name,
                 uint16_t *len, struct oofs_entry *old, int *have)
{
    struct oofs_entry d, p;
    int err = tool_resolve(&v, to, &d);

    *have = 0;
    if (!err && d.kind == OOFS_KIND_FOLDER) {
        *parent = d.id;
        memcpy(name, sname, slen);
        *len = slen;
        err = oofs_lookup(&v, d.id, name, *len, old);
        if (!err)
            *have = 1;
        else if (err != OOFS_ENOENT)
            die("%s: %s", vpath(to), oofs_strerror(err));
        return;
    }
    if (!err) {
        *parent = d.parent;
        memcpy(name, d.name, d.name_length);
        *len = d.name_length;
        *old = d;
        *have = 1;
        return;
    }
    if (err != OOFS_ENOENT)
        die("%s: %s", vpath(to), err == OOFS_ENAME ? "not a name a volume can hold" : oofs_strerror(err));
    err = tool_split(&v, to, &p, name, len);
    if (err)
        die("%s: %s", vpath(to), err == OOFS_ENAME ? "not a name a volume can hold" : oofs_strerror(err));
    *parent = p.id;
}

static int cmd_unpack(int argc, char **argv)
{
    struct osg_in in;
    struct oofs_entry old;
    struct stat st;
    char why[600], top[OOFS_OSG_NAME_MAX + 1];
    uint8_t sname[OOFS_NAME_MAX], name[OOFS_NAME_MAX];
    uint16_t len;
    uint32_t parent, id;
    int fd, err, n, have;

    if (argc != 3)
        usage();
    fd = open(argv[1], O_RDONLY);
    if (fd < 0 || fstat(fd, &st) < 0)
        die("%s: %s", argv[1], strerror(errno));
    in.get = fd_get;
    in.user = &fd;
    in.size = (uint64_t)st.st_size;
    /* the whole file checked before the volume is opened: a damaged or hostile one changes nothing */
    err = osg_verify(&in, why, sizeof why);
    if (!err)
        err = osg_name(&in, top, why, sizeof why);
    if (err)
        die("%s: %s", argv[1], why);
    n = tool_name_in(top, sname);
    if (n < 0)
        die("%s: a name no volume can hold", argv[1]);
    open_vol(1);
    dest(argv[2], sname, (uint16_t)n, &parent, name, &len, &old, &have);
    if (have) {
        char u[OOFS_NAME_MAX * 2 + 1];
        tool_name_out(name, len, u);
        die("%s: %s is there already", vpath(argv[2]), u);
    }
    err = osg_unpack(&v, &in, parent, name, len, &id, why, sizeof why);
    close(fd);
    if (err)
        die("unpack %s: %s", argv[1], why);
    return EX_OK;
}

/* ---- cp ---- */

static const char *base(const char *p)
{
    const char *s;
    size_t n = strlen(p);

    while (n > 1 && p[n - 1] == '/')
        n--;
    for (s = p + n; s > p && s[-1] != '/'; s--)
        ;
    return s;
}

/* The last component of p, without trailing slashes, in out. */
static void last(const char *p, char *out, size_t cap)
{
    const char *b = base(p);
    size_t n = strcspn(b, "/");

    if (n >= cap)
        n = cap - 1;
    memcpy(out, b, n);
    out[n] = 0;
}

static void host_to_vol(const char *from, uint32_t parent, const uint8_t *name, uint16_t len, int rec, int depth);

/* A host file into a new file name in parent. */
static void file_in(const char *from, uint32_t parent, const uint8_t *name, uint16_t len)
{
    struct oofs_entry e;
    struct oofs_file f;
    uint32_t off = 0, done;
    ssize_t got = 0;
    int fd = open(from, O_RDONLY), err;

    if (fd < 0)
        die("%s: %s", from, strerror(errno));
    err = tool_create(&v, parent, name, len, OOFS_KIND_FILE, 1, &e);
    if (err)
        die("%s: %s", from, oofs_strerror(err));
    err = oofs_open(&v, e.id, &f);
    while (!err && (got = read(fd, chunk, TOOL_CHUNK)) > 0) {
        if ((uint64_t)off + (uint64_t)got > OOFS_LENGTH_MAX)
            err = OOFS_EFBIG;
        else
            err = oofs_write(&v, &f, off, chunk, (uint32_t)got, &done);
        off += (uint32_t)got;
    }
    if (!err && got < 0)
        err = OOFS_EIO;
    close(fd);
    if (err) {
        oofs_remove(&v, parent, name, len);     /* no half copy left */
        die("%s: %s", from, oofs_strerror(err));
    }
}

static void host_to_vol(const char *from, uint32_t parent, const uint8_t *name, uint16_t len, int rec, int depth)
{
    struct stat st;
    struct oofs_entry e;
    struct dirent *de;
    DIR *d;
    uint8_t cn[OOFS_NAME_MAX];
    int n, err;

    if (stat(from, &st) < 0)
        die("%s: %s", from, strerror(errno));
    if (S_ISREG(st.st_mode)) {
        file_in(from, parent, name, len);
        return;
    }
    if (!S_ISDIR(st.st_mode))
        die("%s: not a file or a folder", from);
    if (!rec)
        die("%s: a folder (cp -r)", from);
    if (depth > TOOL_DEPTH)
        die("%s: folders nested deeper than %d", from, TOOL_DEPTH);
    err = tool_create(&v, parent, name, len, OOFS_KIND_FOLDER, 0, &e);
    if (err)
        die("%s: %s", from, oofs_strerror(err));
    d = opendir(from);
    if (!d)
        die("%s: %s", from, strerror(errno));
    while ((de = readdir(d)) != 0) {
        char *sub;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        n = tool_name_in(de->d_name, cn);
        if (n < 0)
            die("%s/%s: not a name a volume can hold", from, de->d_name);
        sub = malloc(strlen(from) + strlen(de->d_name) + 2);
        if (!sub)
            die("no memory");
        sprintf(sub, "%s/%s", from, de->d_name);
        host_to_vol(sub, e.id, cn, (uint16_t)n, rec, depth + 1);
        free(sub);
    }
    closedir(d);
}

static void vol_to_host(const struct oofs_entry *e, const char *to, int rec, int force, int depth)
{
    struct oofs_entry c;
    struct oofs_file f;
    uint32_t off = 0, got;
    char cname[OOFS_NAME_MAX * 2 + 1];
    int fd, err;

    if (e->kind == OOFS_KIND_FOLDER) {
        if (!rec)
            die("%s: a folder (cp -r)", to);
        if (depth > TOOL_DEPTH)
            die("%s: folders nested deeper than %d", to, TOOL_DEPTH);
        if (mkdir(to, 0777) < 0 && !(errno == EEXIST && force))
            die("%s: %s", to, strerror(errno));
        for (err = oofs_readdir(&v, e->id, 0, &c); !err; err = oofs_readdir(&v, e->id, &c, &c)) {
            char *sub;
            tool_name_out(c.name, c.name_length, cname);
            sub = malloc(strlen(to) + strlen(cname) + 2);
            if (!sub)
                die("no memory");
            sprintf(sub, "%s/%s", to, cname);
            vol_to_host(&c, sub, rec, force, depth + 1);
            free(sub);
        }
        if (err != OOFS_ENOENT)
            die("%s: %s", to, oofs_strerror(err));
        return;
    }
    fd = open(to, O_WRONLY | O_CREAT | (force ? O_TRUNC : O_EXCL), 0666);
    if (fd < 0)
        die("%s: %s%s", to, strerror(errno), errno == EEXIST ? " (cp -f replaces it)" : "");
    err = oofs_open(&v, e->id, &f);
    while (!err && off < f.length) {
        err = oofs_read(&v, &f, off, chunk, TOOL_CHUNK, &got);
        if (!err && got == 0)
            err = OOFS_ECORRUPT;
        if (!err && fd_put(&fd, chunk, got))
            die("%s: %s", to, strerror(errno));
        off += got;
    }
    if (close(fd) < 0)
        die("%s: %s", to, strerror(errno));
    if (err)
        die("%s: %s", to, oofs_strerror(err));
}

/* Within the volume: packed into a temporary file and unpacked, so every piece of metadata goes too. */
static void vol_to_vol(const struct oofs_entry *e, const char *from, uint32_t parent, const uint8_t *name,
                       uint16_t len)
{
    struct osg_out out;
    struct osg_in in;
    struct stat st;
    char why[600];
    uint32_t id;
    FILE *tmp = tmpfile();
    int fd, err;

    if (!tmp)
        die("a temporary file: %s", strerror(errno));
    fd = fileno(tmp);
    out.put = fd_put;
    out.user = &fd;
    err = osg_pack(&v, e, &out, why, sizeof why);
    if (!err && fstat(fd, &st) < 0)
        err = OOFS_EIO;
    if (err)
        die("cp %s: %s", from, why);
    in.get = fd_get;
    in.user = &fd;
    in.size = (uint64_t)st.st_size;
    err = osg_unpack(&v, &in, parent, name, len, &id, why, sizeof why);
    fclose(tmp);
    if (err)
        die("cp %s: %s", from, why);
}

static int cmd_cp(int argc, char **argv)
{
    struct oofs_entry s, old;
    struct stat st;
    char hn[OOFS_NAME_MAX * 2 + 2], *to;
    uint8_t sname[OOFS_NAME_MAX], name[OOFS_NAME_MAX];
    uint16_t len;
    uint32_t parent;
    int opt, rec = 0, force = 0, n, have;
    const char *from;

    while ((opt = getopt(argc, argv, "rf")) != -1) {
        if (opt == 'r')
            rec = 1;
        else if (opt == 'f')
            force = 1;
        else
            usage();
    }
    if (argc - optind != 2)
        usage();
    from = argv[optind];
    to = argv[optind + 1];
    if (*from != ':' && *to != ':')
        die("cp: one path at least is the volume's, starting with ':'");
    chunk = malloc(TOOL_CHUNK);
    if (!chunk)
        die("no memory");

    if (*from != ':') {                         /* host to volume */
        last(from, hn, sizeof hn);
        n = tool_name_in(hn, sname);
        if (n < 0)
            die("%s: not a name a volume can hold", from);
        if (stat(from, &st) < 0)
            die("%s: %s", from, strerror(errno));
        open_vol(1);
        dest(to, sname, (uint16_t)n, &parent, name, &len, &old, &have);
        if (have) {
            if (!force || old.kind != OOFS_KIND_FILE || !S_ISREG(st.st_mode))
                die("%s: there already%s", vpath(to), force ? " (and a folder, or from one)" : " (cp -f replaces a file)");
            if (locked(&old))
                die("%s: locked (oofs flags PATH -locked)", vpath(to));
            if (oofs_remove(&v, parent, name, len))
                die("%s: can't be replaced", vpath(to));
        }
        host_to_vol(from, parent, name, len, rec, 0);
        return EX_OK;
    }
    if (*to != ':') {                           /* volume to host */
        char *path;
        open_vol(0);
        must(from, &s);
        if (stat(to, &st) == 0 && S_ISDIR(st.st_mode)) {
            tool_entry_name(&v, &s, hn);
            path = malloc(strlen(to) + strlen(hn) + 2);
            if (!path)
                die("no memory");
            sprintf(path, "%s/%s", to, hn);
            vol_to_host(&s, path, rec, force, 0);
            free(path);
        } else {
            vol_to_host(&s, to, rec, force, 0);
        }
        return EX_OK;
    }
    open_vol(1);                                /* within the volume */
    must(from, &s);
    if (s.id == OOFS_ID_ROOT)
        die("cp: the root folder");
    if (s.kind == OOFS_KIND_FOLDER && !rec)
        die("%s: a folder (cp -r)", vpath(from));
    dest(to, s.name, s.name_length, &parent, name, &len, &old, &have);
    if (have) {
        if (!force || old.kind != OOFS_KIND_FILE || s.kind != OOFS_KIND_FILE || old.id == s.id)
            die("%s: there already%s", vpath(to), force ? " (and a folder, or the same file)" : " (cp -f replaces a file)");
        if (locked(&old))
            die("%s: locked (oofs flags PATH -locked)", vpath(to));
    }
    if (s.kind == OOFS_KIND_FOLDER && tool_inside(&v, parent, s.id))
        die("cp: %s into itself", vpath(from));
    if (have && oofs_remove(&v, parent, name, len))
        die("%s: can't be replaced", vpath(to));
    vol_to_vol(&s, from, parent, name, len);
    return EX_OK;
}

/* ---- bundle ---- */

static void bundle_say(void *user, int level, uint32_t line, const char *msg)
{
    const char *name = user;

    if (line)
        printf("%s: INFO line %lu: %s: %s\n", name, (unsigned long)line, level == BC_PROBLEM ? "problem" : "note",
               msg);
    else
        printf("%s: %s: %s\n", name, level == BC_PROBLEM ? "problem" : "note", msg);
}

static int cmd_bundle(int argc, char **argv)
{
    struct oofs_entry e;
    char name[OOFS_NAME_MAX * 2 + 1];
    uint8_t type[4] = { 'A', 'P', 'P', 'L' }, creator[4];
    int opt, make = 0, r, err;

    while ((opt = getopt(argc, argv, "mt:")) != -1) {
        if (opt == 'm')
            make = 1;
        else if (opt == 't')
            code_arg(optarg, type, "type");
        else
            usage();
    }
    if (argc - optind != 1)
        usage();
    open_vol(make);
    must(argv[optind], &e);
    tool_entry_name(&v, &e, name);
    if (make) {
        if (e.kind != OOFS_KIND_FOLDER)
            die("%s: not a folder: a bundle is a folder", name);
        err = bundle_info_creator(&v, &e, creator);
        if (err == OOFS_ENOENT && memcmp(type, "APPL", 4))
            memset(creator, 0, 4);          /* a document bundle may have no INFO */
        else if (err)
            die("%s: %s", name, err == OOFS_ENOENT ? "INFO names no CREATOR (an application bundle's creator)"
                                : err == OOFS_ECORRUPT ? "INFO's CREATOR isn't a code" : oofs_strerror(err));
        e.flags |= OOFS_FL_BUNDLE;
        memcpy(e.type, type, 4);
        memcpy(e.creator, creator, 4);
        err = oofs_set(&v, e.id, OOFS_SET_FLAGS | OOFS_SET_TYPE | OOFS_SET_CREATOR, &e);
        if (err)
            die("%s: %s", name, oofs_strerror(err));
    }
    r = bundle_check(&v, &e, bundle_say, name);
    if (r < 0)
        die("%s: %s", name, oofs_strerror(r));
    if (r) {
        printf("%s: %d problem%s\n", name, r, r == 1 ? "" : "s");
        close_vol();
        return EX_PROBLEMS;
    }
    printf("%s: a sound bundle\n", name);
    return EX_OK;
}

int main(int argc, char **argv)
{
    static const struct { const char *name; int (*fn)(int, char **); } cmds[] = {
        { "ls", cmd_ls }, { "info", cmd_info }, { "cp", cmd_cp }, { "mkdir", cmd_mkdir }, { "rm", cmd_rm },
        { "settype", cmd_settype }, { "flags", cmd_flags }, { "pack", cmd_pack }, { "unpack", cmd_unpack },
        { "bundle", cmd_bundle }
    };
    size_t i;
    int r;

    if (argc < 3 || argv[1][0] == '-')
        usage();
    image = argv[1];
    if (oofs_hostclock_env(&clk)) {
        fprintf(stderr, "oofs: bad SOURCE_DATE_EPOCH %s (seconds since 1970, UTC, 1980-2107)\n",
                getenv("SOURCE_DATE_EPOCH"));
        return EX_USAGE;
    }
    for (i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        if (!strcmp(argv[2], cmds[i].name)) {
            /* the command's own options: getopt sees the command as its argv[0] */
            optind = 1;
            r = cmds[i].fn(argc - 2, argv + 2);
            close_vol();
            free(chunk);
            return r;
        }
    usage();
    return EX_USAGE;
}
