OOFS, the One Off FileSystem
============================

OOFS is the native file system of OODOS 2.x, the OO-2's operating system: folders, names of up to 255 Latin-1
characters that sort in dictionary order, file IDs that never change, a type and creator for each file, Finder
info, an attribute stream, and change counters, so that a GUI can draw a folder without opening its files. Its
shape comes from HFS (a B-tree catalog, threads, extents with an overflow tree); it is little-endian, with 32-bit
block numbers, and not compatible with HFS.

It is written once, in portable C, and that code is the format's reference: a library (`liboofs`) that runs in a
Linux FUSE driver and the host tools, and in OODOS 2.x on the 65C816 (its `OOFS.BIN`, compiled by oocc); later in the
emulator and the storage card's firmware. This repository holds the library, the FUSE driver, the tools, their tests and golden images, and the
format's byte-level spec, for OOFS volumes only. The CP/M driver and the sector cache are OODOS 2.x's, in oodos.

**The design record** is oodos's
[hw/future/fs.md](https://github.com/jeffersonjhunt/oodos/blob/dd33f9813d166f236aaac80e2c6134e8dec27a6b/hw/future/fs.md): why OOFS is as it is, what the
owner has decided and what is proposed. The link is to one commit: the file is no longer on oodos's main branch. The byte-level spec here follows it.

## What's here

| Path | What |
|---|---|
| [`spec/format.md`](spec/format.md) | the on-disk format, version 1 (frozen; version 0's layout): the volume header, the bitmap, B-tree nodes, the catalog's records, extents, the attribute stream, dates, flags, the version rule, and the points decided at F0-F7 |
| [`spec/single.md`](spec/single.md) | OO-Single, the transfer format (decided at F7: the owner, 2026-12-04) (its footer, its metadata, a folder and a bundle, a reader's rules), the manifest's grammar and keys, and the bundle check's rules |
| [`spec/order.md`](spec/order.md) | how a name becomes a key: the fold to lower case and the 256-place order |
| `spec/order.bin`, `spec/fold.bin` | the order and fold tables, 256 bytes each (generated) |
| [`include/oofs_order.h`](include/oofs_order.h) | the same tables for the C (generated) |
| [`tools/gen_order.py`](tools/gen_order.py) | writes the three files above |
| [`tools/check_order.py`](tools/check_order.py) | checks the tables against order.md's rules; fails loudly |
| [`spec/registry.md`](spec/registry.md) | who assigns type, creator and class codes (decided: the owner, 2026-12-03), how an arriving file gets a type, and the class table |
| [`spec/registry.txt`](spec/registry.txt) | the registry as data: classes, types, creators and the extension table (a seed, grown by additions only) |
| [`tools/gen_crc32c.py`](tools/gen_crc32c.py) | the CRC-32C table in `lib/bytes.c` (256 constants, a byte at a time); `--check` checks it |
| [`tools/check_registry.py`](tools/check_registry.py) | checks the registry: valid, unique codes, one class a type, extensions to registered types, registry.md's tables against the data; `--write` generates the library's extension table and the tool's codes |
| [`include/oofs_registry.h`](include/oofs_registry.h) | the registry's extension table, for types by extension (generated) |
| [`include/oofs_registry_codes.h`](include/oofs_registry_codes.h) | the registered classes, types (with their classes) and creators, for `oofs bundle` (generated) |
| [`include/oofs.h`](include/oofs.h) | `liboofs`'s interface: the error codes, the accessors, CRC-32, dates, names, the block device and clock callbacks, the context, the volume header, the bitmap, `oofs_mkfs`, mount and unmount, the catalog's calls, files, the attribute stream's items, types by extension, `oofs_check`, groups (`oofs_begin`, `oofs_end`) and the durability promise (at `oofs_sync`); OO-Single's footer and metadata, and the manifest's parser (F7) |
| [`lib/`](lib/) | `liboofs`: one module a piece, the code that runs on Linux and in OODOS 2.x on the 65C816, and later on the RP2350: the node layer (`node.c`), the B-tree (`btree.c`), the catalog (`catalog.c`), streams (`stream.c`), files (`file.c`), the attribute stream's items (`attr.c`), types by extension (`types.c`), fsck's walk of the trees (`walk.c`) and of streams and the bitmap (`own.c`), the intent log (`log.c`), OO-Single's footer and metadata (`single.c`), the manifest's parser (`manifest.c`); `oofs_int.h` is the modules' shared internals, not an interface |
| [`host/`](host/) | the Linux side of the callbacks: an image file or a whole device (pread, pwrite, fsync), a RAM device for tests, the host's clock. Not the library |
| [`cmd/`](cmd/) | `mkfs.oofs`, `fsck.oofs` and `oofs` (`oofs.c`; with `vol.c`, paths and names on a volume; `osg.c`, pack and unpack; `bundle.c`, the bundle check; `tool.h` between them) |
| [`fuse/`](fuse/) | `oofs-fuse` (`oofs_fuse.c`, libfuse 3's low-level interface) and what it turns between Linux's terms and the volume's (`fmap.c`: names, errors, dates, modes; no libfuse, so tested without FUSE) |
| [`tests/`](tests/) | the unit tests (`unit.c`; `btree.c` for the nodes, the B-tree and the catalog; `files.c` for streams and files; `meta.c` for metadata: items, types, flags, dates and counters; `log.c` for the intent log; `fmap.c` for `oofs-fuse`'s mapping; `single.c` for OO-Single, the manifest and the bundle check), the model test (`model.c`), the fuzzer (`fuzz.c`: damaged images and OO-Single files), the power-cut harness (`crash.c`), the tool tests (`test_tools.py`; `test_oofs.py` for `oofs`, with an OO-Single writer of its own from the spec), the golden images (`golden/`: format version 1's new volume, and its catalog and files made by `golden.c`; version 0's three, kept as images every tool refuses and as the proof that version 1 changed only the version), and through FUSE: the smoke test (`test_fuse.py`) and pjdfstest's expected failures (`pjdfstest-expected.txt`, checked by `pjdfstest_check.py`) |
| [`tools/check.sh`](tools/check.sh) | the gate's command: both builds, every test that needs no Docker and no FUSE, the tables and the registry |
| [`tools/builder/`](tools/builder/README.md) | the gate, a job on the fleet's Actions runner: the image `tools/check.sh` runs in there ([`Dockerfile`](tools/builder/Dockerfile)) and the runbook; the workflow is [`.gitea/workflows/gate.yaml`](.gitea/workflows/gate.yaml) |
| [`tools/fuse-check.sh`](tools/fuse-check.sh) | `oofs-fuse`'s tests in a container ([below](#the-docker-route)): the smoke test, pjdfstest, fsx, real workloads, extended attributes and `oofs`'s OO-Single round trip; [`tools/fuse-tests.sh`](tools/fuse-tests.sh) is what runs inside, from [`tools/docker/Dockerfile`](tools/docker/Dockerfile)'s image |

```sh
python3 -I tools/gen_order.py      # regenerate the tables
python3 -I tools/check_order.py    # check them
python3 -I tools/check_registry.py # check the registry, registry.md's tables and the library's table
python3 -I tools/check_registry.py --write   # after a change to spec/registry.txt: the library's table again
python3 -I tools/gen_crc32c.py --check       # the library's CRC-32C table against the polynomial
```

All need only Python 3's standard library.

## Building and checking

A plain `Makefile` (a C library, three tools and test binaries need nothing CMake adds) and a C99 compiler
(`cc`, gcc here):

```sh
tools/check.sh      # the gate's command: both builds, every test, the tables and registry, the object sizes (seconds)
tools/check.sh --long   # and the model test and the power-cut harness at length, and 10 minutes of fuzzing
tools/fuse-check.sh     # oofs-fuse's tests, in Docker (minutes): see "Mounting on Linux"
make                # build/rel (-Os) and build/san (-fsanitize=address,undefined)
make test           # the unit and tool tests on both builds (not the intent log's test or the power-cut harness: check.sh runs those)
make size           # the library's object sizes
```

Every file compiles with `-std=c99 -Wall -Wextra -Werror -pedantic`, and the library's with
`-Wstack-usage=256` as well (the rule of a small stack). `make` builds the library twice: `build/rel` at `-Os`,
whose object sizes `check.sh` prints, and `build/san` with the address and undefined behaviour sanitizers, which
runs every test again.

**The gate, at a branch's end, is `tools/check.sh` run as a job on the fleet's Actions runner,** started on
request for a pushed commit: `forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)"`, then
`forge.py gate wait oofs <run> --limit <seconds>` (the sdlc skill's `forge.py`). [`.gitea/workflows/gate.yaml`](.gitea/workflows/gate.yaml)
runs `tools/check.sh` on a fresh clone, in an image built from [`tools/builder/Dockerfile`](tools/builder/Dockerfile)
(pinned: the base by digest, the packages by a snapshot of Debian's archive), and puts the mark `gate` on the
commit, which is the gate's record. On 2026-12-27 that took 45 seconds on the runner, and 60 from the request to
the mark; a wait for a busy build host comes on top. When the runner is out of reach, the owner is told: there is
no fallback. `tools/fuse-check.sh` (Docker and a FUSE mount) runs there too, on the build host's Docker, as the
gate's word `fuse`: `--args fuse` (oofs issue 21). [AGENTS.md](AGENTS.md) has the rules and the exit codes; the
[runbook](tools/builder/README.md) has what a run needs, the settings, and the undo. All of these need the project's own hosts: anywhere else, run `tools/check.sh` itself.

```sh
build/rel/mkfs.oofs -s 64M -L Work work.oofs   # a 64 MiB volume in a new image file
build/rel/fsck.oofs work.oofs                  # check it, writing nothing (-n is the same)
build/rel/fsck.oofs -y work.oofs               # and repair what it may
```

`mkfs.oofs` takes the size from the image (or `-s`, which creates or resizes an image file), chooses 1 KiB blocks
under 64 MiB and 4 KiB from there (`-b` to choose), 4 KiB nodes (`-n`), a log of 32 nodes (16, or none, when that
would take over an eighth of a small volume; `-l`), and a name (`-L`, UTF-8 in, Latin-1 on the volume). `-T` fixes
the creation time, for reproducible images. With no `-T`, `SOURCE_DATE_EPOCH` (seconds since 1970, UTC), if set,
fixes every tool's clock, `oofs-fuse`'s too; a value that isn't one is an error. A volume fills its image or
device: until the partition map is settled `-s` isn't taken for a block device.

`fsck.oofs` checks the whole volume (stage F3; [format.md](spec/format.md), point 35): both headers and their CRCs;
both trees (the node map and its map nodes, every node's layout, the order of the keys, the links, every record
found again by a search); the catalog: each record's form, a thread for every record and a record for every thread,
every parent a folder, each folder's entries, the volume's counts and `next_id`; every stream (a file's data, an
attribute stream, the catalog itself): its extents in the record or the header, its overflow records in order,
its blocks exactly what its length needs, every extent inside the volume; every overflow record's owner; and the
bitmap as exactly the union of what owns each block, no block owned twice; and (F5), on a volume otherwise sound,
every attribute stream's items (the magic, the count, the tags valid and in order, each item inside the stream and
at most 65,536 bytes, the pads 0, no empty stream) and `CUSTOM_ICON` against an `ICON` item. Exit codes as fsck's: 0 clean, 1
repaired, 4 errors left, 8 an operational error (no image, an I/O error, another format version), 16 usage.
Without `-y` it never writes. With `-y` it repairs the alternate header from a good primary, the primary from a
good alternate (with `next_id` past every ID in the catalog), the free, file and folder counts and `next_id`; and,
when nothing else is wrong, a folder's `entries`, overflow records no stream owns (deleted) and the bitmap's bits
(blocks nothing owns freed, owned blocks marked); and, when nothing is left wrong, sets CLEAN, clears DAMAGED and
writes `checked` (points 23-24, 30-31, 35). From F5, `-y` also sets an attribute stream's wrong count, drops a
stream that breaks the format's rules (its blocks and overflow records then freed), and clears `CUSTOM_ICON` with no
`ICON`, a reserved flag bit and `BUNDLE` on a file (point 45). A block owned twice, or a stream that disagrees with
its length, is reported and left. `fsck.oofs` gives the library a map of a bit a block, so that it marks owners in one pass; the
library alone uses its second node buffer, a window of blocks a pass. From F6 it finds the intent log first: without
`-y` it checks the volume as the next mount will see it, through the log's transactions, and says how many; with
`-y` it writes them to their places first, as a mount would (point 52).

### `oofs`, the command set

For a machine without FUSE, and for what FUSE can't say (F7; [single.md](spec/single.md), points 54-63):

```sh
build/rel/oofs work.oofs ls -l /Apps            # TYPE CREA flags size modified name
build/rel/oofs work.oofs info -x :/Apps/notes.txt   # every field and item (-x: the items' bytes)
build/rel/oofs work.oofs cp -r ~/src :/src      # in (a type by extension), out, or within (all metadata kept)
build/rel/oofs work.oofs settype /a.bin PNGf OODS   # type and creator (none for none)
build/rel/oofs work.oofs flags /a.bin +hidden -archived
build/rel/oofs work.oofs pack /Apps/Docs.app docs.oos      # a file or folder as one OO-Single file
build/rel/oofs other.oofs unpack docs.oos /Apps            # and back, on any volume
build/rel/oofs work.oofs bundle /Apps/Docs.app             # check a bundle; -m to make a folder one
```

Volume paths are from the root; a leading `:` marks one (required by `cp`, where either side may be the host's).
The commands are `ls [-l]`, `info [-x]`, `cp [-r] [-f]`, `mkdir [-p]`, `rm [-r] [-f]`, `settype PATH TYPE
[CREATOR]`, `flags PATH [+|-]FLAG...` (the words of `user.oofs.flags`; none shows them), `pack [-f] PATH FILE`,
`unpack FILE PATH` and `bundle [-m [-t TYPE]] PATH`; `oofs` alone lists them. Names are UTF-8 on the command line
and Latin-1 on the volume, as under `oofs-fuse`. What only reads (`ls`, `info`, `pack`, `cp` out, `bundle`
without `-m`, `flags` with none) mounts the volume read-only; what writes refuses a volume with no log that wasn't
unmounted cleanly (`fsck.oofs -y` first). `rm`, `settype` and `cp -f` refuse a
`LOCKED` entry (`rm -f` removes it). Exit codes: 0 done, 1 failed (the reason on standard error), 2 usage, 4 a
bundle with problems.

**OO-Single** is a file's data, then its metadata (kind, flags, type, creator, dates, Finder info, its name in
UTF-8 and its attribute stream whole), then a 32-byte footer with CRC-32Cs; a folder's data is its entries'
OO-Single files, so a bundle travels as one file with its flag, type and creator. `unpack` checks the whole file
before it writes anything, makes names one at a time inside the target (never a path), and removes what it made
if it fails after that. **The bundle check** reads INFO with the library's manifest parser and reports, plainly and
by line, every problem: the flag, the type and creator against the registry, the keys an application needs,
`COMMAND`'s `.816` and each module present and of type `X816`, `DOCTYPE`'s extensions, icons and role, and every
type and `class:` named registered. It changes nothing; `-m` sets `BUNDLE`, `APPL` and INFO's creator first.

## Installing on Linux

The tools need a C99 compiler and `make`; `oofs-fuse` needs libfuse 3 as well, its headers to build and its
`fusermount3` to mount as a user.

```sh
sudo apt install build-essential pkg-config libfuse3-dev fuse3      # Debian, Ubuntu
sudo dnf install gcc make pkgconf-pkg-config fuse3-devel fuse3      # Fedora
sudo pacman -S base-devel fuse3                                     # Arch

make && make fuse                  # the tools and oofs-fuse, in build/rel (and the sanitizer build in build/san)
tools/check.sh                     # optional: every test, a few seconds
sudo make install                  # mkfs.oofs, fsck.oofs, oofs and oofs-fuse into /usr/local/bin
make install PREFIX=$HOME/.local   # or for one user, into ~/.local/bin, no sudo
sudo make uninstall                # takes them out again (the same PREFIX)
```

`make install` installs the `-Os` build (`build/rel`). Without libfuse 3's headers, `make fuse` fails and
`make install` installs the other three tools and says that `oofs-fuse` wasn't; the `oofs` command reads and
writes a volume without FUSE. `DESTDIR` works as usual, for packaging.

Mounting needs `/dev/fuse` (every current distribution has it) and nothing more: an ordinary user mounts on a
folder they own, and only that user sees the files. To let other users in, add `user_allow_other` to
`/etc/fuse.conf` (as root) and mount with `-o allow_other`, which `oofs-fuse` passes to libfuse; the kernel still
checks the permissions that `uid`, `gid` and `umask` give.

## Mounting on Linux

```sh
build/rel/mkfs.oofs -s 1G -L Work work.oofs
build/rel/oofs-fuse work.oofs ~/mnt/work                  # mounted: use it with any program
build/rel/oofs-fuse -o uid=1000,gid=1000,umask=022,noatime work.oofs ~/mnt/work
fusermount3 -u ~/mnt/work                                  # unmount: CLEAN is set as the driver exits
build/rel/fsck.oofs work.oofs
```

`make fuse` builds `oofs-fuse` (both builds, like the rest) where libfuse 3's headers are installed
(`pkg-config fuse3`); without them, use [the Docker route](#the-docker-route). It runs in the background until
unmounted; `-f` keeps it in the foreground and `-d` adds libfuse's trace.

**The options,** after `-o`, as vfat's where they share a name:

| Option | What |
|---|---|
| `uid=N`, `gid=N` | the owner and group every file and folder shows (the volume keeps none): by default the user mounting |
| `umask=OOO` | the permission bits taken from 0777 for every file and folder (octal): by default the process's umask. Files show the execute bits too, as vfat's do, so that a program built or unpacked on the volume runs |
| `noatime` | never write an access date (otherwise the library's `relatime` rule: [format.md](spec/format.md), point 1) |
| `ro` | read-only: nothing on the image changes, the access dates included |
| `-s` | one thread: always so, whether given or not, since the library is single-threaded |

The image is locked (`flock`) while mounted, exclusively for a read-write mount and shared for a read-only one: a
second read-write mount, `mkfs.oofs` and `fsck.oofs` refuse it ("in use"). A volume not unmounted cleanly is
mounted anyway (read-write too, unless DAMAGED or LOCKED): the library replays the intent log's transactions and
takes the free count again from the bitmap, and the driver says how many it replayed. Every request is one
transaction, a request that is several library calls one group (a create with its type and lock, a rename over a
file, an unlink that makes the orphan folder, a `setattr` of a size with other fields), so a driver killed, or a
machine that loses power, leaves each whole or not there, in order, and nothing that returned before the last
`fsync` lost ([format.md](spec/format.md), points 46-48). A volume with no log that wasn't unmounted cleanly is
refused read-write until `fsck.oofs -y` has seen it (point 50).

**The mapping** (oodos's design record, "The libfuse 3 mapping"):

- A file's ID is its inode number, the root folder's 1; the driver keeps no table of inodes, and every call finds
  the record again by its ID. A folder's link count is always 2 (the volume doesn't count subfolders), a file's 1.
- Owner, group and mode are the mount's. The LOCKED flag shows as the write bits clear: `chmod a-w` sets it,
  `chmod u+w` (any write bit) clears it, and every other bit of a chmod is ignored, as vfat's quiet option does; a
  file or folder made with no write bit is made LOCKED. The kernel checks permissions (`default_permissions`), so
  root may still write a locked file ([format.md](spec/format.md), point 38). `chown` to the mount's own owner and
  group succeeds and changes nothing; to any other it is `EPERM`.
- Dates are the volume's, local time through the host's zone, at two-second steps: a time set by `touch` or
  `utimensat` is rounded down to an even second, and clamped to 1980-01-01 00:00:00 to 2107-12-31 23:59:58. The
  change time is the modification date; a date of 0 (none) shows as 1970-01-01. `rsync` wants
  `--modify-window=1`. The creation date is `user.oofs.crtime` (below); the birth time isn't reported, as libfuse
  3.17 has no `statx` operation.
- Names are UTF-8 to Linux and Latin-1 on the volume, turned at this boundary. A folder lists `.`, `..` and its
  entries in OOFS's dictionary order; names are case-insensitive and keep their case. **A change of case alone**
  (`mv readme README`) never reaches the driver: the kernel finds both names are one inode and does nothing, as on
  vfat; rename through another name (`mv readme x && mv x README`).
- A plain rename over a file replaces it, and over an empty folder too, as POSIX asks; a folder into itself is
  `EINVAL`. A file unlinked or replaced while it is open stays readable and writable until its last close, in a
  hidden folder at the root ([format.md](spec/format.md), point 39), which the driver empties at every mount and
  unmount and which no listing shows.
- `read`, `write` and `truncate` go straight to the library; a write that fills the volume returns what it wrote
  (a short write) and the next gets `ENOSPC`; a write or truncate past 4 GiB − 1 is `EFBIG`. There are no holes:
  a write past the end writes the zeros before it. `fsync` (of a file or a folder) is `oofs_sync`, a barrier that
  makes every request that has returned durable (the image's `fsync`); `flush` does nothing, every write being on
  the image already. The kernel's page
  cache stands in for a sector cache (`keep_cache`, no writeback cache).
- `statfs` gives the volume's blocks and free blocks, 255 for a name's length, and as many more files as there
  are free blocks or IDs left, whichever is fewer.
- **Types by extension:** a file made gets the type its extension gives in the registry's table
  ([registry.md](spec/registry.md); `BINA` if none), and a rename that changes the extension gives the new one's
  while the type is still the one the old name gave, so that a file saved through a temporary name gets its real
  name's type; a type anyone set is kept ([format.md](spec/format.md), point 42).

### Extended attributes

The design's `user.oofs.*` table ([format.md](spec/format.md), point 44), read and written with any program:
`getfattr`, `setfattr`, `cp -a`, `tar --xattrs`, `rsync -X`.

| Attribute | What | Its value |
|---|---|---|
| `user.oofs.type`, `user.oofs.creator` | the type and creator | four bytes as they are; fewer are padded with spaces; empty or four spaces is none |
| `user.oofs.flags` | the flags | words separated by commas: `locked`, `hidden`, `system`, `bundle` (a folder's), `customicon` (only with an `ICON` item), `archived`. `locked` is the write bits too |
| `user.oofs.finder` | Finder info | 32 bytes as they are; fewer are padded with zeros |
| `user.oofs.crtime` | the creation date | `YYYY-MM-DD HH:MM:SS`, the volume's own (local) time, two-second steps |
| `user.oofs.backup` | the backup date | the same form; kept as the attribute stream's item `BKUP` (point 41) |
| `user.oofs.a.TAG` | each item of the attribute stream | its bytes, up to 65,536; `TAG` is 1-4 printable ASCII characters, the first not a space (`CMNT`, `ICON`, `PREV` are OOFS's; a tag with no capital first is an application's) |
| `user.oofs.change` | a folder's change counter | decimal; read only, and read by name: not listed, so that copies don't carry it |

A field with nothing in it (none, 0, all zeros) isn't listed and answers `ENODATA`. The list gives the items first
and the flags last, so that a program copying them in order sets `customicon` after `ICON` and `archived` after
the items, whose change clears it. `tar` still drops `archived`: it writes a file's data after its attributes, and
a data change clears the flag. Changing an item clears `ARCHIVED` and moves the folder's and the volume's change
counters, as a write does, but not the modification date. The refusals:

| What | errno |
|---|---|
| no such attribute, or a field with nothing in it | `ENODATA` |
| a buffer too small for the value or the list | `ERANGE` |
| a value past its field (5 bytes of type, 33 of Finder info) or an item past 65,536 bytes | `E2BIG` |
| a value that isn't one (a word that isn't a flag, a date that isn't one, `bundle` on a file, `customicon` without `ICON`), an item's tag that isn't one | `EINVAL` |
| `XATTR_CREATE` of one there, `XATTR_REPLACE` of one not there | `EEXIST`, `ENODATA` |
| setting `user.oofs.change` | `EPERM` |
| any other `user.*` name (set; a read is `ENODATA`), and every other namespace (`security.*`, `trusted.*`, `system.*`) | `ENOTSUP` |
| a change on a read-only mount | `EROFS` |

**What a volume refuses,** with the error a Linux program expects:

| What | errno |
|---|---|
| a hard link, a symbolic link | `EPERM` |
| a device file, a FIFO, a socket | `EPERM` |
| a name with a character outside Latin-1, a control character, `:`, the no-break space or the soft hyphen, or bytes that aren't UTF-8 | `EILSEQ` |
| a name over 255 UTF-8 bytes (so over 255 characters) | `ENAMETOOLONG` |
| a name differing only by case from one already in the folder (`O_EXCL`, `mkdir`) | `EEXIST` |
| `.` and `..` as names (the kernel never sends them) | `EINVAL` |
| `RENAME_EXCHANGE` | `EINVAL` |
| `.oofs-orphans` at the root, the driver's own | `EPERM` (and `ENOENT` to a lookup) |
| a volume that breaks the format's rules | `EUCLEAN` ("structure needs cleaning": `fsck.oofs`) |

### The Docker route

`tools/fuse-check.sh` runs `oofs-fuse`'s tests where neither FUSE nor libfuse 3 needs installing: in a Docker
container given `/dev/fuse` and `CAP_SYS_ADMIN`, the least FUSE needs (no `--privileged`, no other capability, no
seccomp change; AppArmor's default profile is left off, as Debian 13's denies `mount`), with no network, capped at 12 cores and 4 GB of memory, removed
when it exits, and bounded at 80 minutes inside. Its image is
[`tools/docker/Dockerfile`](tools/docker/Dockerfile): Debian 13 pinned by digest, with build-essential,
libfuse3-dev, fuse3, attr, pkg-config and Python 3 from Debian's archive, and pjdfstest, fsx (from xfstests) and cc65's
source fetched from their public repositories at pinned commits when the image is built. The working tree goes in
on standard input as a tar (with a git bundle of `HEAD`), not by a bind mount, so the container writes nothing
here.

```sh
tools/fuse-check.sh                  # everything: smoke, pjdfstest, fsx (quick), workloads, xattrs, single
tools/fuse-check.sh smoke fsx        # only some parts: smoke, pjdfstest, fsx, workloads, xattrs, single
tools/fuse-check.sh cc65-lib1        # the workloads with half of cc65 built on the volume; cc65-lib2, the other half
tools/fuse-check.sh fsx-big          # fsx at length (a million operations a run): fsx-small1, fsx-small2, fsx-flush, fsx-big, fsx-direct
```

- **The smoke test** (`tests/test_fuse.py`, on both builds): files of 0 bytes to 3 MiB and folders written and read
  through the kernel, appends, overwrites, gaps and truncates, readdir's order with `.` and `..`, a 600-entry folder
  emptied while it is read, renames and replacements, every refusal above with its errno, the mapping's owner, mode,
  locked flag, dates and statfs, a file unlinked while open, a second mount and `fsck.oofs` refused while mounted,
  `ro` and `noatime`, and the daemon killed (F6: after an `fsync`, with writes, a rename over a file, a folder
  and an item not synced, and in the middle of a stream of writes; each time `fsck.oofs` finds only CLEAN clear,
  the next mount replays the log, every request that returned is there, and `fsck.oofs` is clean after); and F5's: types by extension on create and rename, every `user.oofs.*`
  attribute set, read, listed in order and removed, an item at 65,536 bytes and one past, short buffers,
  `XATTR_CREATE` and `XATTR_REPLACE`, every refusal above, and `setfattr` and `getfattr`. Each volume ends
  `fsck.oofs` clean.
- **pjdfstest**, run as root on a volume mounted `umask=022`, against
  [`tests/pjdfstest-expected.txt`](tests/pjdfstest-expected.txt): every failure listed with its reason (the
  mount's owner and modes, no links, no special files, two-second dates, folders' link count, no holes); an
  unlisted failure, or a listed one that passes, fails the run.
- **fsx** (xfstests'): random reads, writes, truncates and mapped reads and writes against a copy in memory, on
  files up to 1 MiB and up to 4 MiB, through the page cache with flushes and with `O_DIRECT` past it; 20,000
  operations a run. At length, a million operations a run and big files up to 16 MiB, in five parts of their own
  (`fsx-small1`, `fsx-small2`, `fsx-flush`, `fsx-big`, `fsx-direct`), each a run (oofs issue 25). The operations the driver doesn't have
  (fallocate, hole punching and the rest) are left out.
- **Real workloads:** `git clone` of this repository from the bundle and `git fsck`; this repository built on the
  volume and its unit tests run there; cc65's source tarball unpacked and compared with a copy off the volume;
  with the part `cc65-lib1`, cc65's compiler, utilities and half its libraries' targets built on the volume and a
  program compiled and linked there, and with `cc65-lib2`, the other half of its libraries built there (by a
  compiler built off it): together, cc65's `make all` (its whole build was about an hour on the runner, so each
  half is a run of its own: oofs issues 23 and 25); then the unpacked tree deleted with `rm -r`. Each build has a bound. Each ends with an unmount and
  `fsck.oofs` clean.
- **Extended attributes kept by real programs** (`xattrs`): a tree with a bundle, types, items (one of 40,000
  bytes), flags (`locked` by `chmod`, `customicon` with its `ICON`, `archived`), Finder info and both dates is
  copied with `cp -a` on the volume and through `tar --xattrs` to a second volume; `getfattr -R -d`'s dumps are the
  same (but `archived` after `tar`, above), and each volume ends `fsck.oofs` clean.

## The plan

The design's stages, each ending with its tests and a clean `fsck.oofs`. The format is frozen as **version 1**
(tag `format-1`, for OODOS 2.0: the owner, 2026-12-05): version 0's layout with the header's `version` 1. A volume
made from here on is kept: a later version only adds, under [the version rule](spec/format.md#the-version-rule).
Version 0, the draft, was disposable and is no longer read: every tool refuses it, naming both versions; copy its
files off with the tools from before `format-1` and make the volume again.

| Stage | What |
|---|---|
| **F0** | the format, version 0: the byte-level spec and the fold and order table (this) |
| **F1** | the library's base: the block devices (a file, RAM), the volume header and its copy, the bitmap, `mkfs.oofs`, and `fsck.oofs` for those (built) |
| **F2** | the catalog: the B-tree (insert, delete, split, merge), threads, lookup by path and by ID; the model test and the fuzzer start (built) |
| **F3** | files: extents in the record and the overflow tree; read, write, truncate, delete (built) |
| **F4** | `oofs-fuse`, read and write, with the mount options; pjdfstest and fsx. From here a volume is usable on Linux (built) |
| **F5** | metadata: types by extension, flags, Finder info, the attribute stream, change counters, the extended attributes (built) |
| **F6** | crash safety: the power-cut harness, and the intent log it showed was needed; the durability promise (built; F6b: an index of the log's homes, point 53; F6c: CRC-32C a byte at a time) |
| **F7** | the rest of `oofs`: OO-Single's pack and unpack, bundle and manifest checks (built; points 54-63 decided, the owner, 2026-12-04) |
| **F8** | the freeze: format version 1, version 0's layout, with its golden images; version 0 refused (built) |

What gets built: `liboofs` (the driver over block device callbacks: no FUSE, no CP/M, no sector cache),
`oofs-fuse` (libfuse 3, the low-level interface, a file's ID as its inode), `mkfs.oofs` and `fsck.oofs`, and `oofs`,
the command set for machines without FUSE.

## Rules for the C

From the design, so that the code that runs on Linux is the code that runs on the 65C816 and the RP2350:

- **C99, without floating point, variable-length arrays or recursion.** B-tree walks keep their path in an array
  bounded by the tree's largest depth (16: [format.md](spec/format.md#b-tree-nodes)).
- **`int` may be 16 bits** (the 65C816's compilers): a `uint16_t` then doesn't widen to `int`, so comparing it with
  an `int` compares unsigned, and a signed counter that goes below 0 never ends a loop. Cast the `uint16_t` to `int`
  (or count with unsigned types) where a signed value meets one; and no `int` holds more than 16 bits' worth. OODOS's
  S1 trial (2026-12-04; its `test/s1` has since been removed from oodos) built the library with a 16-bit `int` and found two such loops in `node.c`.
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
  parent folder's through the intent log; an overflow lookup reads the extents tree's nodes a sector at a time; a part-sector
  write reads its sector first. A caller's cache keeps the trees' upper nodes, the record's leaf, the parent's leaf
  and the sector in part between calls, which turns a small write's six or so node reads into none; on Linux the
  page cache under the image file does that already.
- **Code size is watched,** per module: OODOS 2.x's `OOFS.BIN` links the library, compiled by oocc, and it has to
  fit beside OODOS.

And for the books and the spec: our own words. OOFS is inspired by HFS; nothing here is copied from Apple's
documentation or any other specification.

## Testing, as the design plans it

`fsck.oofs` after every test; a model test (random operations against the library and an in-memory model); fuzzing
mount and `fsck.oofs` with damaged images; a power-cut harness; pjdfstest, fsx and real workloads through FUSE;
and golden images, one set for each format version, read by every build: version 1's read clean and made again
byte for byte, version 0's refused.

**The power-cut harness** (`tests/crash.c`, F6) runs seeded sequences of the model's operations (create, mkdir,
write, overwrite, a gap, truncate both ways, rename, move, a rename over a file and a create with its type as
`oofs-fuse` makes them, remove, rmdir, items set and removed, flags and types set, sync) over a device that records
every write and barrier, on volumes of 512-byte and 1 KiB blocks and 2 and 4 KiB nodes. Then, for every write (or
a sample, `-c`), it builds the disk a power cut there leaves: the write not done; a prefix of its sectors; any of
them; and any of the sectors written since the last barrier (a disk that reorders). Each disk must: give
`fsck.oofs -n` nothing but what a crash may leave (CLEAN clear); mount; hold a state the durability promise allows
(the operations up to one of those the barriers leave open, each whole, the bytes written over in place allowed
either way); and after a mount and unmount, fsck clean, and `-y` keeping the contents. It reports what broke by
operation and by kind of cut, and each operation's writes, sectors and barriers. `-S` syncs after every
operation; `-w` lists the writes; `-k N` keeps the reordered cut at write *N* as `crash-cut.img`.

## Licence

MIT, as the other OO-1 and OO-2 repositories: [LICENSE](LICENSE).

The One Off names and logos (OOFS, OODOS and the rest) are trademarks of One Off Endeavors, LLC, not under the
licence: [TRADEMARKS.md](TRADEMARKS.md).
