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

```sh
python3 -I tools/gen_order.py      # regenerate the tables
python3 -I tools/check_order.py    # check them
python3 -I tools/check_registry.py # check the registry
```

Both need only Python 3's standard library.

## The plan

The design's stages, each ending with its tests and a clean `fsck.oofs`. Until the format is frozen as version 1,
before OODOS 2.x's driver ships, images are disposable: a volume's version must match the tool's exactly.

| Stage | What |
|---|---|
| **F0** | the format, version 0: the byte-level spec and the fold and order table (this) |
| F1 | the library's base: the block devices (a file, RAM), the volume header and its copy, the bitmap, `mkfs.oofs`, and `fsck.oofs` for those |
| F2 | the catalog: the B-tree (insert, delete, split, merge), threads, lookup by path and by ID; the model test and the fuzzer start |
| F3 | files: extents in the record and the overflow tree; read, write, truncate, delete |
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
- **Code size is watched,** per module, once a 65C816 C compiler is chosen: the library has to fit beside OODOS.

And for the books and the spec: our own words. OOFS is inspired by HFS; nothing here is copied from Apple's
documentation or any other specification.

## Testing, as the design plans it

`fsck.oofs` after every test; a model test (random operations against the library and an in-memory model); fuzzing
mount and `fsck.oofs` with damaged images; a power-cut harness; pjdfstest, fsx and real workloads through FUSE;
and golden images, one for each format version, read by every build.
