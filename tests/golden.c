/* golden.c: makes the golden images tests/test_tools.py decodes by the spec alone and compares, made again, with
 * the committed (gzipped) bytes. Each is a 1 MiB volume of 1 KiB blocks and 2 KiB nodes, made at a fixed time.
 *
 * The catalog image, tests/golden/v0-cat-1m.oofs: nested folders and empty files, names in mixed case and
 * Latin-1, and enough long names that the catalog grows past its first two nodes, splits its root, and is two
 * deep. Some entries are renamed, moved and removed after they are made, so the image holds the result of each
 * call.
 *
 * The files image, tests/golden/v0-files-1m.oofs (F3): files of 0, 1, 1,024, 1,025, 5,000 and 102,400 bytes, one
 * of 12 blocks fragmented into the extents tree (3 extents in its record, 8 in one overflow record and 1 in a
 * second) by a file written in turns with it and then removed, one grown past its end over a gap and one
 * truncated, and a folder with an attribute stream (one comment item). Byte i of the file made with seed s is
 * (7i + 13s + i / 256) mod 256.
 *
 *   golden [files] out.img */
#include <stdio.h>
#include <string.h>
#include "oofs.h"
#include "oofs_host.h"

#define SECTORS 2048u

static uint8_t nodes[OOFS_NODE_BUFS * OOFS_NODE_MAX];
static struct oofs_ramdev ram;
static struct oofs v;
static int bad;

static uint32_t mk(uint32_t parent, const char *name, uint16_t kind)
{
    struct oofs_entry e;
    int err = oofs_create(&v, parent, (const uint8_t *)name, (uint16_t)strlen(name), kind, &e);

    if (err) {
        fprintf(stderr, "golden: create %s: %s\n", name, oofs_strerror(err));
        bad = 1;
        return 0;
    }
    return e.id;
}

static uint8_t data[102400];

/* len bytes of seed s's pattern from offset off, written to id at off. */
static void put(uint32_t id, uint32_t s, uint32_t off, uint32_t len)
{
    struct oofs_file f;
    uint32_t i, done;
    int err;

    for (i = 0; i < len; i++)
        data[i] = (uint8_t)(7 * (off + i) + 13 * s + (off + i) / 256);
    err = oofs_open(&v, id, &f);
    if (!err)
        err = oofs_write(&v, &f, off, data, len, &done);
    if (err) {
        fprintf(stderr, "golden: write %lu: %s\n", (unsigned long)id, oofs_strerror(err));
        bad = 1;
    }
}

static void files_image(void)
{
    static const uint8_t comment[22] = { 'O', 'O', 'A', 'T', 0, 0, 1, 0, 'C', 'M', 'N', 'T', 5, 0, 0, 0,
                                         'h', 'e', 'l', 'l', 'o', 0 };
    struct oofs_file f;
    uint32_t docs, frag, pad, grown, cut, i, done;

    docs = mk(1, "Docs", OOFS_KIND_FOLDER);                      /* 16 */
    put(mk(docs, "empty", OOFS_KIND_FILE), 1, 0, 0);             /* 17 */
    put(mk(docs, "one", OOFS_KIND_FILE), 2, 0, 1);               /* 18 */
    put(mk(docs, "block", OOFS_KIND_FILE), 3, 0, 1024);          /* 19 */
    put(mk(docs, "block+1", OOFS_KIND_FILE), 4, 0, 1025);        /* 20 */
    put(mk(docs, "Odd.txt", OOFS_KIND_FILE), 5, 0, 5000);        /* 21 */
    put(mk(1, "Big.bin", OOFS_KIND_FILE), 6, 0, 102400);         /* 22 */
    frag = mk(1, "Fragmented", OOFS_KIND_FILE);                  /* 23 */
    pad = mk(1, "pad", OOFS_KIND_FILE);                          /* 24 */
    for (i = 0; i < 12; i++) {
        put(frag, 7, i * 1024, 1024);
        put(pad, 8, i * 1024, 1024);
    }
    grown = mk(docs, "Grown", OOFS_KIND_FILE);                   /* 25: 100 bytes, a gap, 100 more */
    put(grown, 9, 0, 100);
    put(grown, 9, 3000, 100);
    cut = mk(docs, "Cut", OOFS_KIND_FILE);                       /* 26: 10,000 bytes cut to 2,500 */
    put(cut, 10, 0, 10000);
    if (oofs_open(&v, cut, &f) || oofs_truncate(&v, &f, 2500)
        || oofs_remove(&v, 1, (const uint8_t *)"pad", 3)
        || oofs_open_fork(&v, docs, OOFS_FORK_ATTR, &f) || oofs_write(&v, &f, 0, comment, 22, &done)) {
        fprintf(stderr, "golden: truncate, remove or the attribute stream\n");
        bad = 1;
    }
}

int main(int argc, char **argv)
{
    static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 12, 0, 0 } };
    struct oofs_mkfs_opts o;
    char name[256];
    uint32_t docs, games, music, old;
    int i, files = argc == 3 && !strcmp(argv[1], "files");
    FILE *f;

    if (argc != 2 && !files) {
        fprintf(stderr, "usage: golden [files] out.img\n");
        return 2;
    }
    if (oofs_ramdev_init(&ram, SECTORS))
        return 2;
    oofs_init(&v, &ram.dev, oofs_hostclock, &clk, nodes, OOFS_NODE_MAX);
    memset(&o, 0, sizeof o);
    o.total_blocks = SECTORS / 2;
    o.block_shift = 10;
    o.node_shift = 11;
    o.log_nodes = 0;
    o.name = (const uint8_t *)(files ? "Files" : "Catalog");
    o.name_length = files ? 5 : 7;
    if (oofs_mkfs(&v, &o) || oofs_mount(&v, 0)) {
        fprintf(stderr, "golden: mkfs\n");
        return 1;
    }
    if (files) {
        files_image();
        if (bad || oofs_unmount(&v))
            return 1;
        goto out;
    }
    docs = mk(1, "Documents", OOFS_KIND_FOLDER);                 /* 16 */
    games = mk(1, "Games", OOFS_KIND_FOLDER);                    /* 17 */
    music = mk(1, "Music", OOFS_KIND_FOLDER);                    /* 18 */
    mk(1, "README", OOFS_KIND_FILE);                             /* 19 */
    mk(docs, "Letter.txt", OOFS_KIND_FILE);                      /* 20 */
    mk(docs, "\xC9" "t\xE9", OOFS_KIND_FILE);                    /* 21: Été */
    mk(docs, "apple", OOFS_KIND_FILE);                           /* 22 */
    mk(docs, "Zebra", OOFS_KIND_FILE);                           /* 23 */
    old = mk(docs, "Old", OOFS_KIND_FOLDER);                     /* 24 */
    mk(old, "draft", OOFS_KIND_FILE);                            /* 25 */
    mk(games, "Stra\xDF" "e", OOFS_KIND_FILE);                   /* 26: Straße */
    for (i = 0; i < 12; i++) {                                   /* 27-38: long names, to split the root */
        memset(name, 'a' + i, 200);
        sprintf(name + 200, " track %02d", i);
        mk(music, name, OOFS_KIND_FILE);
    }
    /* changes after the fact: a case-only rename, a move, a remove */
    if (oofs_rename(&v, docs, (const uint8_t *)"apple", 5, docs, (const uint8_t *)"Apple", 5)
        || oofs_rename(&v, docs, (const uint8_t *)"zebra", 5, games, (const uint8_t *)"Zebra Game", 10)
        || oofs_remove(&v, old, (const uint8_t *)"DRAFT", 5)) {
        fprintf(stderr, "golden: rename or remove\n");
        bad = 1;
    }
    if (bad || oofs_unmount(&v))
        return 1;
out:
    f = fopen(argv[argc - 1], "wb");
    if (!f || fwrite(ram.data, 512, SECTORS, f) != SECTORS || fclose(f)) {
        fprintf(stderr, "golden: can't write %s\n", argv[argc - 1]);
        return 1;
    }
    oofs_ramdev_free(&ram);
    return 0;
}
