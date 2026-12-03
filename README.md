OOFS, the One Off FileSystem
============================

OOFS is the native file system of OODOS 2.x, the OO-2's operating system: folders, names of up to 255 Latin-1
characters that sort in dictionary order, file IDs that never change, a type and creator for each file, Finder
info, an attribute stream, and change counters, so that a GUI can draw a folder without opening its files. Its
shape comes from HFS (a B-tree catalog, threads, extents with an overflow tree); it is little-endian, with 32-bit
block numbers, and not compatible with HFS.

It is written once, in portable C, and that code is the format's reference: a library (`liboofs`) that runs in a
Linux FUSE driver and the host tools first, then in the emulator, the storage card's firmware and OODOS 2.x on the
65C816. This repository holds the library, the FUSE driver, the tools, their tests and golden images, and the
format's byte-level spec, for OOFS volumes only. The CP/M driver and the sector cache are OODOS 2.x's, in oodos.

**The design record** is oodos's
[hw/future/fs.md](https://github.com/jeffersonjhunt/oodos/blob/main/hw/future/fs.md): why OOFS is as it is, what the
owner has decided and what is proposed. The byte-level spec here follows it.

## What's here

| Path | What |
|---|---|
| [`spec/format.md`](spec/format.md) | the on-disk format, version 0: the volume header, the bitmap, B-tree nodes, the catalog's records, extents, the attribute stream, dates, flags, the points decided at F0 and those still open |
| [`spec/order.md`](spec/order.md) | how a name becomes a key: the fold to lower case and the 256-place order |
| `spec/order.bin`, `spec/fold.bin` | the order and fold tables, 256 bytes each (generated) |
| [`include/oofs_order.h`](include/oofs_order.h) | the same tables for the C (generated) |
| [`tools/gen_order.py`](tools/gen_order.py) | writes the three files above |
| [`tools/check_order.py`](tools/check_order.py) | checks the tables against order.md's rules; fails loudly |
| [`spec/registry.md`](spec/registry.md) | *proposed:* who assigns type, creator and class codes, how an arriving file gets a type, and the class table |
| [`spec/registry.txt`](spec/registry.txt) | the registry as data: classes, types, creators and the extension table (a seed, grown by additions only) |
| [`tools/check_registry.py`](tools/check_registry.py) | checks the registry: valid, unique codes, one class a type, extensions to registered types |
| [`include/oofs.h`](include/oofs.h) | `liboofs`'s interface: the error codes, the accessors, CRC-32, dates, names, the block device and clock callbacks, the context, the volume header, the bitmap, `oofs_mkfs`, mount and unmount, the catalog's calls, files, `oofs_check` |
| [`lib/`](lib/) | `liboofs`: one module a piece, the code that runs on Linux and later on the 65C816 and the RP2350: the node layer (`node.c`), the B-tree (`btree.c`), the catalog (`catalog.c`), streams (`stream.c`), files (`file.c`), fsck's walk of the trees (`walk.c`) and of streams and the bitmap (`own.c`); `oofs_int.h` is the modules' shared internals, not an interface |
| [`host/`](host/) | the Linux side of the callbacks: an image file or a whole device (pread, pwrite, fsync), a RAM device for tests, the host's clock. Not the library |
| [`cmd/`](cmd/) | `mkfs.oofs` and `fsck.oofs` |
| [`tests/`](tests/) | the unit tests (`unit.c`; `btree.c` for the nodes, the B-tree and the catalog; `files.c` for streams and files), the model test (`model.c`), the fuzzer (`fuzz.c`), the tool tests (`test_tools.py`), and the golden images (`golden/`: a new volume, and a catalog and files made by `golden.c`) |
| [`tools/check.sh`](tools/check.sh) | the repository's one gate |

```sh
python3 -I tools/gen_order.py      # regenerate the tables
python3 -I tools/check_order.py    # check them
python3 -I tools/check_registry.py # check the registry
```

Both need only Python 3's standard library.

## Building and checking

A plain `Makefile` (a C library, two tools and a test binary need nothing CMake adds) and a C99 compiler
(`cc`, gcc here):

```sh
tools/check.sh      # the gate: both builds, every test, the tables and registry, the object sizes (seconds)
tools/check.sh --long   # and the model test at length and 10 minutes of fuzzing
make                # build/rel (-Os) and build/san (-fsanitize=address,undefined)
make test           # the unit and tool tests on both builds
make size           # the library's object sizes
```

Every file compiles with `-std=c99 -Wall -Wextra -Werror -pedantic`, and the library's with
`-Wstack-usage=256` as well (the rule of a small stack). `make` builds the library twice: `build/rel` at `-Os`,
whose object sizes `check.sh` prints, and `build/san` with the address and undefined behaviour sanitizers, which
runs every test again.

```sh
build/rel/mkfs.oofs -s 64M -L Work work.oofs   # a 64 MiB volume in a new image file
build/rel/fsck.oofs work.oofs                  # check it, writing nothing (-n is the same)
build/rel/fsck.oofs -y work.oofs               # and repair what it may
```

`mkfs.oofs` takes the size from the image (or `-s`, which creates or resizes an image file), chooses 1 KiB blocks
under 64 MiB and 4 KiB from there (`-b` to choose), 4 KiB nodes (`-n`), a log of 32 nodes (16, or none, when that
would take over an eighth of a small volume; `-l`), and a name (`-L`, UTF-8 in, Latin-1 on the volume). `-T` fixes
the creation time, for reproducible images. A volume fills its image or device: until the partition map is settled
`-s` isn't taken for a block device.

`fsck.oofs` checks the whole volume (stage F3; [format.md](spec/format.md), point 35): both headers and their CRCs;
both trees (the node map and its map nodes, every node's layout, the order of the keys, the links, every record
found again by a search); the catalog: each record's form, a thread for every record and a record for every thread,
every parent a folder, each folder's entries, the volume's counts and `next_id`; every stream (a file's data, an
attribute stream, the catalog itself): its extents in the record or the header, its overflow records in order,
its blocks exactly what its length needs, every extent inside the volume; every overflow record's owner; and the
bitmap as exactly the union of what owns each block, no block owned twice. Exit codes as fsck's: 0 clean, 1
repaired, 4 errors left, 8 an operational error (no image, an I/O error, another format version), 16 usage.
Without `-y` it never writes. With `-y` it repairs the alternate header from a good primary, the primary from a
good alternate (with `next_id` past every ID in the catalog), the free, file and folder counts and `next_id`; and,
when nothing else is wrong, a folder's `entries`, overflow records no stream owns (deleted) and the bitmap's bits
(blocks nothing owns freed, owned blocks marked); and, when nothing is left wrong, sets CLEAN, clears DAMAGED and
writes `checked` (points 23-24, 30-31, 35). A block owned twice, or a stream that disagrees with its length, is
reported and left. `fsck.oofs` gives the library a map of a bit a block, so that it marks owners in one pass; the
library alone uses its second node buffer, a window of blocks a pass.

## The plan

The design's stages, each ending with its tests and a clean `fsck.oofs`. Until the format is frozen as version 1,
before OODOS 2.x's driver ships, images are disposable: a volume's version must match the tool's exactly.

| Stage | What |
|---|---|
| **F0** | the format, version 0: the byte-level spec and the fold and order table (this) |
| **F1** | the library's base: the block devices (a file, RAM), the volume header and its copy, the bitmap, `mkfs.oofs`, and `fsck.oofs` for those (built) |
| **F2** | the catalog: the B-tree (insert, delete, split, merge), threads, lookup by path and by ID; the model test and the fuzzer start (built) |
| **F3** | files: extents in the record and the overflow tree; read, write, truncate, delete (built) |
| F4 | `oofs-fuse`, read and write, with the mount options; pjdfstest and fsx. From here a volume is usable on Linux |
| F5 | metadata: types by extension, flags, Finder info, the attribute stream, change counters, the extended attributes |
| F6 | crash safety: the power-cut harness, ordered writes, and the intent log if the harness shows it is needed |
| F7 | the rest of `oofs`: OO-Single's pack and unpack, bundle and manifest checks |

What gets built: `liboofs` (the driver over block device callbacks: no FUSE, no CP/M, no sector cache),
`oofs-fuse` (libfuse 3, the low-level interface, a file's ID as its inode), `mkfs.oofs` and `fsck.oofs`, and `oofs`,
the command set for machines without FUSE.

## Rules for the C

From the design, so that the code that runs on Linux is the code that runs on the 65C816 and the RP2350:

- **C99, without floating point, variable-length arrays or recursion.** B-tree walks keep their path in an array
  bounded by the tree's largest depth (16: [format.md](spec/format.md#b-tree-nodes)).
- **No `malloc` in the library.** The caller gives it a context holding its buffers (the cache, the node buffers);
  the Linux frontends may allocate around it.
- **Bytes on disk go through accessors** (`get16le`, `put32le`), never a struct laid over a buffer, which a host's
  padding and alignment would break. That is why the spec gives every field's offset and width.
- **A small stack:** no large locals; node buffers live in the context.
- **The block device and the clock are callbacks:** read and write N sectors at an LBA, a write barrier, the time.
- **Errors are return codes,** one set for every driver, which the FUSE frontend turns into `errno` values and
  OODOS into its own.
- **Two node buffers** in the context (`OOFS_NODE_BUFS`): a split holds the node and its new sibling, a merge or a
  borrow the node and its neighbour; the parent is changed after, from the path, and the header record, map bits
  and neighbours' links a sector at a time through the sector buffer.
- **Files need no more** (F3): a file's bytes go straight between the caller's buffer and the device, whole sectors
  at a time; a sector written in part is read, changed and written through the context's sector buffer; zeros are
  written from a node buffer. The extents tree is searched a sector at a time through a second sector buffer
  (`xsec`), so that a stream's overflow extents are found without a node buffer, even in the middle of a catalog
  change (the catalog's own). The context grew by about 700 bytes: that sector, an overflow record being built and
  the one last found, and the record's extents in hand. A file handle is the caller's 12 bytes: the ID and the
  fork, nothing to close.
- **No sector cache in the library:** it is OODOS's, under every driver. Each file call finds the record again by
  its ID (two catalog searches, their root and index nodes read again each time) and writes the record and its
  parent folder's in place; an overflow lookup reads the extents tree's nodes a sector at a time; a part-sector
  write reads its sector first. A caller's cache keeps the trees' upper nodes, the record's leaf, the parent's leaf
  and the sector in part between calls, which turns a small write's six or so node reads into none; on Linux the
  page cache under the image file does that already.
- **Code size is watched,** per module, once a 65C816 C compiler is chosen: the library has to fit beside OODOS.

And for the books and the spec: our own words. OOFS is inspired by HFS; nothing here is copied from Apple's
documentation or any other specification.

## Testing, as the design plans it

`fsck.oofs` after every test; a model test (random operations against the library and an in-memory model); fuzzing
mount and `fsck.oofs` with damaged images; a power-cut harness; pjdfstest, fsx and real workloads through FUSE;
and golden images, one for each format version, read by every build.
