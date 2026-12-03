/* golden.c: makes the catalog golden image, tests/golden/v0-cat-1m.oofs (committed gzipped), byte for byte the
 * same each time: a 1 MiB volume of 1 KiB blocks and 2 KiB nodes, made at a fixed time, with nested folders and
 * empty files, names in mixed case and Latin-1, and enough long names that the catalog grows past its first two
 * nodes, splits its root, and is two deep. Some entries are renamed, moved and removed after they are made, so
 * the image holds the result of each call. tests/test_tools.py decodes it by the spec alone and compares a
 * fresh one with the committed bytes.
 *
 *   golden out.img */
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

int main(int argc, char **argv)
{
    static struct oofs_hostclock clk = { 1, { 2026, 12, 3, 12, 0, 0 } };
    struct oofs_mkfs_opts o;
    char name[256];
    uint32_t docs, games, music, old;
    int i;
    FILE *f;

    if (argc != 2) {
        fprintf(stderr, "usage: golden out.img\n");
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
    o.name = (const uint8_t *)"Catalog";
    o.name_length = 7;
    if (oofs_mkfs(&v, &o) || oofs_mount(&v, 0)) {
        fprintf(stderr, "golden: mkfs\n");
        return 1;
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
    f = fopen(argv[1], "wb");
    if (!f || fwrite(ram.data, 512, SECTORS, f) != SECTORS || fclose(f)) {
        fprintf(stderr, "golden: can't write %s\n", argv[1]);
        return 1;
    }
    oofs_ramdev_free(&ram);
    return 0;
}
