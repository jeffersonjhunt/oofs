# The OOFS on-disk format, version 1

The byte-level layout of an OOFS volume: what `liboofs`, `mkfs.oofs` and `fsck.oofs` read and write. The design
behind it, and why, is oodos's design record,
[hw/future/fs.md](https://github.com/jeffersonjhunt/oodos/blob/dd33f9813d166f236aaac80e2c6134e8dec27a6b/hw/future/fs.md) (this spec follows it as of
oodos `fc61ea7`). OOFS takes its shape from HFS (a B-tree catalog, file IDs, threads, extents with an overflow
tree) and is not compatible with it.

**Version 1 is frozen** (the owner, 2026-12-05, for OODOS 2.0; oofs tag `format-1`). Its layout is version 0's,
the working draft's, unchanged: the header's `version` is the only byte that differs. A later version only adds,
under [the version rule](#the-version-rule), and version 0's images, declared disposable, are no longer read. The
points this spec raised while it was version 0 were all decided by the owner, on 2026-12-03 and 2026-12-04
([Decided at F0](#decided-at-f0), [the later points](#open-in-version-0)); they keep the words they were decided
in, "version 0" among them, and hold for version 1.

Contents: [conventions](#conventions), [the volume](#the-volume), [the volume header](#the-volume-header),
[reserved IDs](#reserved-file-ids), [extents and streams](#extents-and-streams), [the bitmap](#the-allocation-bitmap),
[B-tree nodes](#b-tree-nodes), [the catalog](#the-catalog), [the extents overflow tree](#the-extents-overflow-tree),
[the attribute stream](#the-attribute-stream), [dates](#dates), [types and creators](#types-and-creators),
[flags](#flags), [change counters](#change-counters), [the intent log](#the-intent-log),
[a new volume](#a-new-volume), [sizes](#record-and-node-sizes), [the version rule](#the-version-rule),
[decided at F0](#decided-at-f0), [open points](#open-in-version-0).

## Conventions

- **Little-endian** throughout: `u16` and `u32` are unsigned integers, low byte first. `u8` is a byte.
- **`char[n]`** is *n* bytes kept in order, the first character at the lowest offset (types, creators, tags, the
  magic numbers).
- **Offsets** are in bytes, in hex with `0x` where a structure is long, from the start of the structure the table
  describes. Every field's offset and width is given, because the C reads and writes each field by accessors
  (`get16le`, `put32le`), never by laying a struct over a buffer.
- **Reserved** bytes, bits and values are written as 0 and, in version 1, a reader refuses a volume where they
  aren't (`fsck.oofs` reports them). Only a later version may give one a meaning ([the version rule](#the-version-rule)).
- **Block** is the volume's allocation unit, *B* bytes; **node** is a B-tree's unit, *N* bytes. A **block
  number** is a `u32` counted from the volume's first byte (block 0).
- **Alignment.** Every multi-byte field inside a node is at an even offset, so a 16-bit load reaches it; the
  structures are laid out so that `u32`s are at offsets that are multiples of 4 from their record's data where
  that costs nothing. Nothing depends on it: the accessors read any offset.
- **KiB, MiB** are 1,024 and 1,048,576 bytes.

## The volume

| Rule | Value |
|---|---|
| Where it starts | on a 1 MiB boundary of its device (a sector number that is a multiple of 2,048 for 512-byte sectors). Until the partition map is settled, a volume fills its image or device and starts at byte 0 |
| Block size *B* | 2^`block_shift`, `block_shift` 9-16: 512 bytes to 64 KiB. `mkfs.oofs` chooses 1 KiB for a volume under 64 MiB and 4 KiB otherwise, unless told |
| Node size *N* | 2^`node_shift`, `node_shift` 11-13: 2, 4 or 8 KiB. `mkfs.oofs` chooses 4 KiB unless told. *N* may be smaller or larger than *B* |
| Its length | `total_blocks` × *B*. Bytes of the device past that are not the volume's |
| Bytes 0-1023 | reserved for a boot loader: OOFS neither reads nor writes them after `mkfs.oofs`, which zeroes them |
| Bytes 1024-1535 | the volume header |
| The last 512 bytes | the alternate header: bytes `total_blocks` × *B* − 512 to `total_blocks` × *B* − 1 |

The blocks that hold bytes 0-1535 (blocks 0-2 at *B* = 512, block 0 at 2 KiB and up) and the volume's last block
are marked in use in the bitmap and belong to no stream. At *B* = 1 KiB, block 0 is the boot area and block 1 holds
the header.

## The volume header

512 bytes. The primary is at byte 1024 of the volume; the alternate, identical but for `copy` and `crc`, in the
volume's last 512 bytes.

| Offset | Width | Field | Meaning and valid values |
|---|---|---|---|
| `0x000` | `char[4]` | `magic` | `OOFS` (`4F 4F 46 53`) |
| `0x004` | `u16` | `version` | the format's version: **1** ([the version rule](#the-version-rule)) |
| `0x006` | `u8` | `block_shift` | log2 of *B*, 9-16 |
| `0x007` | `u8` | `node_shift` | log2 of *N*, 11-13 |
| `0x008` | `u8` | `name_encoding` | **0**: Latin-1 ([order.md](order.md)). Any other value is refused in version 1; 1 is kept for UTF-8 |
| `0x009` | `u8` | `copy` | 0 in the primary, 1 in the alternate |
| `0x00A` | `u16` | `volume_flags` | bit 0 `CLEAN`: the volume isn't mounted for writing, and was last unmounted cleanly; cleared (and written) when a driver mounts it read-write, set again at its unmount. Bit 1 `LOCKED`: a driver mounts it read-only. Bit 2 `DAMAGED`: a driver or `fsck.oofs` found it inconsistent; mounting it read-write waits for `fsck.oofs`. Bits 3-15 reserved |
| `0x00C` | `u32` | `total_blocks` | blocks in the volume. At least enough for the structures below; the volume's length is `total_blocks` × *B*, at most 2^32 − 1 blocks |
| `0x010` | `u32` | `free_blocks` | blocks whose bitmap bit is 0. Kept by the driver; `fsck.oofs` recounts |
| `0x014` | `u32` | `next_id` | the ID the next file or folder made gets: greater than every ID ever given on this volume, at least 16. IDs are never given twice ([point 9](#decided-at-f0)) |
| `0x018` | `u32` | `change` | the volume's change counter ([change counters](#change-counters)) |
| `0x01C` | `u32` | `file_count` | files on the volume |
| `0x020` | `u32` | `folder_count` | folders on the volume, not counting the root |
| `0x024` | `u32` | `created` | when `mkfs.oofs` made it ([dates](#dates)) |
| `0x028` | `u32` | `modified` | when it was last changed |
| `0x02C` | `u32` | `checked` | when `fsck.oofs` last found it consistent; 0 never |
| `0x030` | `char[4]` | `writer` | who last mounted it read-write, four characters (`OOFL` for `liboofs` on Linux, say): a clue for `fsck.oofs`, never a test |
| `0x034` | `u32` | | reserved |
| `0x038` | `u32` | `bitmap_start` | the [bitmap](#the-allocation-bitmap)'s first block |
| `0x03C` | `u32` | `bitmap_blocks` | its length in blocks: exactly ⌈`total_blocks` / (8*B*)⌉ |
| `0x040` | `u32` | `log_start` | the [intent log](#the-intent-log)'s first block |
| `0x044` | `u32` | `log_blocks` | its length in blocks: 32 nodes' worth by default, at least 16 nodes' worth; 0 only on tiny test volumes ([point 6](#decided-at-f0)) |
| `0x048` | `u32` | `extents_length` | the [extents overflow tree](#the-extents-overflow-tree)'s length in bytes |
| `0x04C` | 8 × 8 | `extents_extents` | its extents: 8 of the [extent](#extents-and-streams) form, 64 bytes. All it has: this tree never overflows into itself |
| `0x08C` | `u32` | `catalog_length` | the [catalog](#the-catalog)'s length in bytes |
| `0x090` | 8 × 8 | `catalog_extents` | its first 8 extents, 64 bytes; more in the extents tree under ID 2 |
| `0x0D0` | `u8` | `name_length` | the volume name's length, 1-63, and at most 63 bytes once written as UTF-8 ([point 7](#decided-at-f0)) |
| `0x0D1` | `u8[63]` | `name` | the volume name as typed, Latin-1 under [order.md](order.md)'s rules, not folded; bytes past `name_length` 0 |
| `0x110` | 236 | | reserved |
| `0x1FC` | `u32` | `crc` | CRC-32 of bytes `0x000`-`0x1FB` (the reflected polynomial `0xEDB88320`, start `0xFFFFFFFF`, final XOR `0xFFFFFFFF`: zlib's `crc32`) |

**Checks at mount,** each a refusal, not a guess: `magic`; `version` ([the rule](#the-version-rule)); `crc`;
`block_shift`, `node_shift` and `name_encoding` in range; `copy` 0 at byte 1024 and 1 at the end; reserved bytes 0;
`bitmap_blocks` as above; the bitmap, the log and every extent of the two trees inside the volume, clear of
the boot area's and header's blocks and the last block, and not overlapping one another; each tree's length a multiple of *N* and equal to
its blocks × *B*; `free_blocks` ≤ `total_blocks`; `next_id` ≥ 16.

**Which copy is read.** The primary, if it passes. If it doesn't, `fsck.oofs` (not an ordinary mount) reads the
alternate. Finding the alternate without the primary's `total_blocks`: it is in the last 512 bytes of some
`total_blocks` × *B* at or below the device's size; `fsck.oofs` tries the device's end rounded down to each *B*
from 64 KiB to 512 bytes and takes the first copy that passes.

**When the alternate is written:** by `mkfs.oofs`; whenever a field from `0x038` to `0x0CF` (where the bitmap,
log and trees are) or the volume name changes; and at a clean unmount. The counters in it may lag the primary's;
`fsck.oofs` recounts them.

## Reserved file IDs

IDs are `u32`. Files and folders get theirs from `next_id`; the system's are fixed:

| ID | What |
|---|---|
| 0 | none: the root folder's parent, and an empty field |
| 1 | the root folder (FUSE's root inode) |
| 2 | the catalog, as the owner of its overflow extents |
| 3 | the extents overflow tree (has no overflow; the number is kept for symmetry and `fsck.oofs`'s reports) |
| 4 | the bitmap |
| 5 | the intent log |
| 6 | kept for a bad-blocks list (none in version 1) |
| 7-15 | reserved |
| 16 up | files and folders |

## Extents and streams

A **stream** is a run of bytes kept in blocks: a file's data, a file's or folder's attribute stream, a B-tree. Its
length is a `u32` count of bytes, so a stream is at most 2^32 − 1 bytes ([point 3](#decided-at-f0)): a larger write or truncate fails (`EFBIG` to Linux).

An **extent** is 8 bytes:

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `u32` | `start` | the first block |
| 4 | `u32` | `count` | the number of blocks, 1 up; 0 marks an unused slot, whose `start` is 0 too |

A stream's extents, in order, cover its blocks in order: the first extent's first block is the stream's block 0.
In a list of extents (a record's, a header's, an overflow record's) the used ones come first and the unused ones
fill the rest. `start` + `count` ≤ `total_blocks`, and no block is in two extents anywhere on the volume.

**How many blocks a stream has.** A file's data or attribute stream has exactly ⌈length / *B*⌉ blocks in version 1
(none when its length is 0); the bytes past the length in its last block are undefined, and written as 0. A
B-tree's length is always its blocks × *B*, a multiple of *N*: node *k* is the stream's bytes *k*·*N* to
(*k*+1)·*N* − 1.

Where the extents are kept: the first in the catalog record (3 for the data, 1 for the attribute stream), or in the
volume header for the two trees (8 each); after those, in the [extents overflow tree](#the-extents-overflow-tree).
The extents tree itself has only the header's 8: it is never needed to find itself, so finding the catalog's
overflow extents never goes round in a circle, and a change that would need its ninth extent fails (`ENOSPC`)
([point 32](#open-in-version-0)).

**No holes.** A stream has every one of its ⌈length / *B*⌉ blocks, so a write past the end, or a truncate that
grows, writes zeros over the gap. The bytes past the length in the last block are read by nobody: a driver writes
zeros there when it writes a block new to the stream, and zeroes them before a grow brings them inside the length
([point 33](#open-in-version-0)).

## The allocation bitmap

`bitmap_blocks` blocks from `bitmap_start`, one bit a block of the volume:

- block *b*'s bit is bit *b* mod 8 (bit 0 the least significant) of the bitmap's byte ⌊*b* / 8⌋;
- 1: in use (by the reserved areas of [the volume](#the-volume), the bitmap itself, the log, a tree, or a stream);
  0: free;
- bits for block numbers from `total_blocks` up, to the end of the bitmap's last block, are 0 and never read.

`fsck.oofs` checks that the 1 bits are exactly the blocks of the reserved areas, the bitmap, the log, and every
extent of every stream, and that `free_blocks` counts the 0s.

## B-tree nodes

The catalog and the extents overflow tree are both B+-trees of *N*-byte nodes: records only in the leaves, the
leaves linked in key order. Node 0 of each is its header node. A node number is a `u32`; 0 never names a child or a
neighbour, so 0 in a link means none.

### The node's layout

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `u32` | `next` | the next node of the same kind and height (the next leaf in key order, the next index node at its height, the next map node); 0 none |
| 4 | `u32` | `prev` | the previous one; 0 none. Map nodes keep 0 |
| 8 | `u8` | `kind` | 1 header, 2 index, 3 leaf, 4 map; 0 and 5-255 invalid |
| 9 | `u8` | `height` | a leaf 1; an index node one more than its children's; header and map nodes 0 |
| 10 | `u16` | `count` | the number of records in the node |
| 12 | `u32` | | reserved (kept for a node check, decided at F6: [point 12](#decided-at-f0)) |
| 16 | ... | records | packed one after another from byte 16, in key order |
| ... | ... | free space | |
| *N* − 2(`count` + 1) | `u16` × (`count` + 1) | offsets | from the node's end backwards |

**The offsets.** The `u16` at *N* − 2 − 2*i* is record *i*'s offset in the node (record 0's is 16), for *i* = 0 to
`count` − 1; the one at *N* − 2 − 2·`count` is where the free space starts. So the offsets read backwards from the
node's end rise; each is even; record *i* is from offset[*i*] to offset[*i*+1] − 1, and its length is their
difference; and the free space is *N* − 2(`count` + 1) − offset[`count`] bytes, 0 or more. Bytes of the free space
are undefined and written as 0.

**A record** is a key, padded with one 0 byte to an even length if it is odd, then the record's data. The key's form
is the tree's ([the catalog key](#the-catalog-key), [the extents key](#the-extents-overflow-tree)); its length is
always known from its own bytes.

- **In a leaf** (kind 3): the key and the record's data.
- **In an index node** (kind 2): a key and a `u32` child node number. Index record *i*'s key is ≤ every key in child
  *i*'s subtree, and every key there is < index record *i*+1's key. The first index record of the leftmost index
  node at each height has the least key of the tree beneath it.

**Depth.** A tree is at most 16 deep (`OOFS_MAX_DEPTH`): a B-tree walk keeps its path in an array of 16, and
`fsck.oofs` refuses a deeper tree. A tree is at most 2^32 − *N* bytes, 2^21 nodes at 2 KiB, so any balance rule
that keeps three records in a non-root index node stays well inside 16; F2's rules must, and do
([point 27](#open-in-version-0)).

### The header node

Node 0, kind 1, height 0, `count` 2:

| Record | Offset in the node | Length | What |
|---|---|---|---|
| 0 | 16 | 64 | the tree's header record |
| 1 | 80 | *N* − 86 | the map record: 1,962, 4,010 or 8,106 bytes at *N* = 2, 4, 8 KiB |

Its offsets are 16, 80 and *N* − 6 (no free space). `next` is the first map node, or 0; `prev` is 0.

**The tree's header record** (64 bytes):

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `u32` | `root` | the root node; 0 when the tree is empty |
| 4 | `u32` | `first_leaf` | the leaf with the least keys; 0 when empty |
| 8 | `u32` | `last_leaf` | the leaf with the greatest; 0 when empty |
| 12 | `u32` | `records` | records in the leaves |
| 16 | `u32` | `nodes` | nodes in the tree: its length / *N* |
| 20 | `u32` | `free_nodes` | nodes whose map bit is 0 |
| 24 | `u16` | `node_size` | *N* in bytes, as the volume header's `node_shift` gives it |
| 26 | `u16` | `max_key` | the longest key, without its pad: 260 in the catalog, 10 in the extents tree |
| 28 | `u16` | `depth` | 0 when empty; else the root's height |
| 30 | `u8` | `tree` | 1 the catalog, 2 the extents overflow tree |
| 31 | 33 | | reserved |

**The map record** and **map nodes.** One bit a node, as the bitmap has: node *k*'s bit is bit *k* mod 8 of byte
⌊*k* / 8⌋, counting the header node's map record first and then each map node's in the order of the `next` chain;
1 in use, 0 free. Node 0 and every map node are in use. Bits for node numbers from `nodes` up are 0 and never read.
A map node is kind 4, height 0, `count` 1, its one record the map's continuation: bytes 16 to *N* − 5 (*N* − 20
bytes); offsets 16 and *N* − 4. The header node's map record covers (*N* − 86) × 8 nodes: 32,080 at 4 KiB.

## The catalog

One tree holds every file's and folder's record and thread. Its leaf records are of three kinds, told apart by the
`u16` at the start of the data:

| `kind` | Record | Its key |
|---|---|---|
| 1 | a folder | the parent's ID and the folder's name |
| 2 | a file | the parent's ID and the file's name |
| 3 | a thread | the file's or folder's own ID and an empty name |

### The catalog key

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `u32` | `parent` | the parent folder's ID; for a thread, the ID the thread is for |
| 4 | `u8` | `name_length` | *n*: 1-255 for a file or folder (0 for the root folder), 0 for a thread |
| 5 | `u8[n]` | `name` | the name's places, a byte a character ([order.md](order.md)): every byte < 131 |
| 5 + *n* | 0 or 1 | pad | a 0 byte when *n* is even |

The key's stored size, *K*, is 5 + *n* rounded up to even: 6 to 260.

**A name** follows [order.md](order.md): 1-255 Latin-1 characters and at most 255 bytes as UTF-8; none of the 69
excluded codes (the control characters `$00`-`$1F` and `$7F`-`$9F`, `/`, `:`, the no-break space `$A0` and the soft
hyphen `$AD`: `EILSEQ` to Linux); not `.` or `..` (`EINVAL`); and not one that differs only in case from a name
already in the folder (`EEXIST`). The volume name follows the same rules, at most 63 characters.

**Comparing two keys:** `parent` as a `u32` number first; then the names byte by byte, unsigned; where one name is
the start of the other, the shorter first. So a folder's thread, (ID, empty), comes just before its entries, (ID,
name), and its entries are a run in dictionary order.

### The file and folder records

After the key, 100 bytes of fixed fields, then the case map. The first 72 bytes are the same for both kinds.

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `u16` | `kind` | 1 folder, 2 file |
| 2 | `u16` | `flags` | [flags](#flags) |
| 4 | `u32` | `id` | the file's or folder's ID: 1 for the root, else 16 up, never changing |
| 8 | `char[4]` | `type` | [types and creators](#types-and-creators) |
| 12 | `char[4]` | `creator` | |
| 16 | `u32` | `created` | [dates](#dates) |
| 20 | `u32` | `modified` | the data's last change (for a folder: its entries') |
| 24 | `u32` | `accessed` | the last read, under the `relatime` rule ([dates](#dates)) |
| 28 | `u32` | `attr_length` | the [attribute stream](#the-attribute-stream)'s length in bytes; 0 none |
| 32 | 8 | `attr_extent` | its first extent; the rest under (`id`, stream 1) in the extents tree |
| 40 | 32 | `finder` | Finder info: the GUI's, opaque to the driver, which only keeps it ([point 8](#decided-at-f0)) |
| **File** | | | |
| 72 | `u32` | `data_length` | the data's length in bytes |
| 76 | 3 × 8 | `data_extents` | its first 3 extents; the rest under (`id`, stream 0) |
| **Folder** | | | |
| 72 | `u32` | `entries` | the files and folders whose parent is this folder (threads aren't entries) |
| 76 | `u32` | `change` | the folder's change counter |
| 80 | 20 | | reserved |
| **Both** | | | |
| 100 | *C* | `case_map` | a bit a character of the key's name: bit *i* mod 8 of byte ⌊*i* / 8⌋ is 1 when character *i* was typed as a capital. *C* is ⌈*n* / 8⌉ rounded up to even: 0 to 32 bytes. Bits past *n* are 0, and a bit is 1 only for a letter that has a capital |

The parent ID is the key's `parent`, not repeated in the data. The record's length is *K* + 100 + *C*.

**The root folder** is the record with key (0, empty name): `id` 1, `kind` 1. It has no name of its own; the volume's
name is the header's.

### The thread record

Every file and folder, the root included, has one: it leads from an ID to the record's key, so that a lookup by ID
(FUSE's inodes) and the path to a file cost a B-tree search each.

| Offset | Width | Field | Meaning |
|---|---|---|---|
| | | key | (`id`, empty name): 6 bytes (4, 0, and the pad) |
| 0 | `u16` | `kind` | 3 |
| 2 | `u16` | `target_kind` | 1 if the ID is a folder's, 2 if a file's |
| 4 | `u32` | `parent` | the record's parent ID: 0 for the root |
| 8 | `u8` | `name_length` | *n*, as in the record's key |
| 9 | `u8[n]` | `name` | the key's name bytes (places, folded): the record's key is (`parent`, `name`) |
| 9 + *n* | 0 or 1 | pad | a 0 byte when *n* is even |

Its length is 6 + (9 + *n* rounded up to even): 16 for the root, 270 at most. It holds no case map: the name as
typed is the record's.

`fsck.oofs` checks that every file and folder record has exactly one thread and every thread one record, with the
same kind, parent and name; that every record's parent is a folder (or 0 for the root alone); and that each folder's
`entries` counts its records.

## The extents overflow tree

Extents past those the catalog record (or, for the catalog, the volume header) holds.

**The key** (10 bytes, even, no pad):

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `u32` | `id` | the file's ID, or 2 for the catalog |
| 4 | `u8` | `stream` | 0 the data (or the catalog's tree), 1 the attribute stream |
| 5 | `u8` | | reserved |
| 6 | `u32` | `position` | the stream's block number at which this record's first extent starts |

Compared as numbers: `id`, then `stream`, then `position`.

**The leaf record's data:** 8 extents, 64 bytes; record length 74. A stream's first overflow record has `position`
equal to the blocks its catalog record's (or header's) extents cover, and each next one's `position` is the last's
plus its extents' blocks. Only a stream's last overflow record may have unused slots. Index records are the key
and a `u32` child: 14 bytes.

## The attribute stream

A file or folder may have one, in its own blocks, `attr_length` bytes, for what most don't have: a custom icon, a
comment, a preview. Its bytes:

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `char[4]` | `magic` | `OOAT` |
| 4 | `u16` | `version` | 0 |
| 6 | `u16` | `items` | the number of items |
| 8 | ... | items | one after another, as below |

**An item:**

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `char[4]` | `tag` | what the item is: four bytes, each `$20`-`$7E`, the first not a space |
| 4 | `u32` | `length` | *L*, the item's bytes |
| 8 | `u8[L]` | value | its bytes, opaque to the driver |
| 8 + *L* | 0 or 1 | pad | a 0 byte when *L* is odd |

Tags are unique in a stream and the items are in ascending order of their tags' bytes; the stream ends exactly
after the last item's pad (`attr_length` = 8 + Σ(8 + *L* rounded up to even)). An empty stream is no stream:
`attr_length` 0, not 8. FUSE shows each item as the extended attribute `user.oofs.a.TAG`. Tags with an upper-case first
letter are OOFS's to assign (`ICON` a custom icon, `CMNT` a comment, `PREV` a preview), others the applications'
([point 16](#decided-at-f0)).

***Decided at F5*** ([points 40, 41 and 43](#open-in-version-0)), decided by the owner on 2026-12-03 as recommended:

- **Limits.** An item's value is at most 65,536 bytes (*L* ≤ 65,536: Linux's largest extended attribute), and a
  stream holds at most 65,535 items (its `u16` count). A reader refuses a stream that breaks any rule above, and
  `fsck.oofs` reports it.
- **The tags OOFS assigns:** `BKUP`, the backup date: 4 bytes, a [date](#dates). `CMNT`, a comment: Latin-1 text,
  no terminator. `ICON` and `PREV`: the GUI's, their forms the icon format's (the design's open question); the
  driver keeps their bytes. `CUSTOM_ICON` is set only while `ICON` is there ([flags](#flags)).
- **A change** to an item rewrites the stream in place: the stream grows first, if it must (all or nothing: a full
  volume changes nothing), the items after the one changed move, and it shrinks last; removing the last item frees
  the stream. A change moves what a change to the stream moves ([point 37](#open-in-version-0)): `ARCHIVED`
  cleared, the parent folder's `change` and the volume's `change` and `modified`, not the record's `modified`.

## Dates

A date is a `u32` in FAT's packed form:

| Bits | Field | Range |
|---|---|---|
| 31-25 | year − 1980 | 0-127: 1980-2107 |
| 24-21 | month | 1-12 |
| 20-16 | day | 1 to the month's last |
| 15-11 | hour | 0-23 |
| 10-5 | minute | 0-59 |
| 4-0 | second ÷ 2 | 0-29 |

Comparing two dates as `u32`s orders them in time. 0 is no date (its month is 0). A date is the machine's local
time, as FAT's is; the FUSE driver converts with the host's time zone ([point 13](#decided-at-f0)).
An odd second is rounded down.

**The access date** is written only when it is older than the modification date or more
than a day old (Linux's `relatime`), so that reading a folder's files doesn't write the catalog for each; a
`noatime` mount never writes it ([point 1](#decided-at-f0)). It is written as the later of the time and the
modification date, so that a clock behind a file's dates doesn't make every read a write.

**The backup date** has no field in the record: ***proposed at F5*** ([point 41](#open-in-version-0)), it is the
attribute stream's item `BKUP`, 4 bytes, a date, on the files a backup tool has dated.

## Types and creators

`char[4]` each: four bytes, compared as a `u32` for equality only. Four 0 bytes or four spaces mean none; a driver
writes 0s. The driver keeps any four bytes as they are.

***Decided ([point 17](#open-in-version-0)):*** who assigns the codes is [registry.md](registry.md)'s rule. A
code that holds an upper-case letter is assigned only by the registry, [`registry.txt`](registry.txt); a code with
none (all lower case, `mydb`) is free for private use and never registered. A code is printable ASCII, with no
leading space, padded with spaces at its end (`ZIP `). The registry's extension table gives a type (`.COM` to
`OCOM`, `.TXT` to `TEXT`, `.SID` to `SIDF`, ...), and a creator where an entry names one, only to a file that
arrives without one, else `BINA`; and, ***proposed at F5*** ([point 42](#open-in-version-0)), a rename that changes
the extension gives the new one's while the type and creator are still the ones the old name's gave.

A document opens with its creator, else its type's owner (the application whose manifest declares the type), else
an application whose manifest lists it under `OPENWITH`. A type's class ([open point 18](#open-in-version-0)) is
the desktop database's, never the catalog record's.

A folder's type and creator are none unless it is a bundle: an application bundle is `APPL` with its application's
creator, a document bundle its document's type and creator.

## Flags

The `u16` at record offset 2:

| Bit | Name | Meaning |
|---|---|---|
| 0 | `LOCKED` | can't be written, truncated, renamed, moved or deleted, nor its metadata changed but for this flag and `accessed`. FUSE shows it as the write bits clear; the library enforces nothing, each driver what its system's permissions allow ([point 38](#open-in-version-0)) |
| 1 | `HIDDEN` | not shown in a listing unless asked |
| 2 | `SYSTEM` | the system's own |
| 3 | `BUNDLE` | a folder the system treats as one thing (an application or a document). A folder's only; on a file it is an error |
| 4 | `CUSTOM_ICON` | the attribute stream holds the icon: set only while it holds an `ICON` item, cleared when that item is removed ([point 43](#open-in-version-0)) |
| 5 | `ARCHIVED` | set by a backup tool; cleared by the driver when the data or attribute stream changes (CP/M's ARC) |
| 6-15 | | reserved |

A driver refuses a reserved bit, `BUNDLE` on a file and `CUSTOM_ICON` without `ICON` (`EINVAL` to Linux);
`fsck.oofs` reports each, and with `-y`, on a volume otherwise sound, clears the bit that can't be and keeps the
rest.

## Change counters

`u32`s, in the volume header (`change`) and each folder record (`change`), compared only for equality, so wrapping
past 2^32 − 1 to 0 is harmless.

- A **folder's** goes up by one whenever an entry is added to it, removed, renamed, or any field of an entry's
  record a listing shows changes (flags, type, creator, dates but `accessed`, lengths, Finder info), its attribute
  stream's items among them.
- The **volume's** goes up by one whenever anything on the volume changes, `accessed` aside.

`mkfs.oofs` starts both at 1.

## The intent log

`log_blocks` blocks from `log_start`, the volume's crash safety (F6; [point 46](#open-in-version-0)). Every change
a driver makes is a *transaction*: its writes to anything but a stream's bytes (the trees' nodes, the bitmap, the
two header copies) go to the log, and reach their places only once the transaction is whole in the log. After a
crash, the next mount writes the log's whole transactions to their places (it *replays* them), in order, so the
volume holds every change up to some point and none of the next. `mkfs.oofs` zeroes the log, which is an empty
one. Its size: 32 nodes by default, at least 16 ([point 6](#decided-at-f0)); a driver may use only the first
sectors of a larger one (the library uses at most 512, 256 KiB).

The log is a run of sectors: sector 0 its header, then the transactions from sector 1, one after another, each a
*descriptor* of *D* sectors followed by the *n* sectors it holds. *D* is the sectors a descriptor needs for the
log's size, ⌈(24 + 4 × *S* + 4) / 512⌉ where *S* is the sectors the driver uses, so that a transaction may fill
the log: 3 for 256 sectors, 5 for 512.

The header (sector 0):

| Offset | Type | Field | Meaning |
|---|---|---|---|
| 0 | 4 bytes | `magic` | `OOLG` |
| 4 | `u16` | `version` | 0 |
| 6 | `u16` | | reserved, 0 |
| 8 | `u32` | `generation` | the log's generation: a transaction counts only if it has the same |
| 12 | 496 bytes | | reserved, 0 |
| 508 | `u32` | `crc` | CRC-32C of bytes 0-507 |

A header that isn't one (all zeros, as `mkfs.oofs` leaves it) is generation 0.

A descriptor (its *D* sectors as one run of bytes):

| Offset | Type | Field | Meaning |
|---|---|---|---|
| 0 | 4 bytes | `magic` | `OOTX` |
| 4 | `u16` | `version` | 0 |
| 6 | `u16` | `desc` | *D* |
| 8 | `u32` | `generation` | the header's |
| 12 | `u32` | `sequence` | 0 for the first transaction of a generation, then one more each |
| 16 | `u32` | `count` | *n*, at least 1 |
| 20 | `u32` | | reserved, 0 |
| 24 | *n* × `u32` | `home` | each sector's place on the volume, in the order the sectors follow; the rest 0 |
| *D* × 512 − 4 | `u32` | `crc` | CRC-32C of the descriptor's bytes before it, then of the *n* sectors |

The check is CRC-32C (Castagnoli: reflected `0x82F63B78`, start and final XOR `0xFFFFFFFF`), not the header's
CRC-32: a CRC-32 run across a sector that ends in its own CRC-32, as a copy of the volume header does, comes out
the same whatever that sector holds, so a header copy torn or never written would pass.

**Replay.** From sector 1: a descriptor counts when its magic, version, `desc`, `generation` and `sequence` are
the expected ones, its *n* sectors fit in the log, and its CRC holds; the first that doesn't ends the log. A home
must be a sector of the volume from sector 2 on, outside the log; a descriptor that passes its CRC and names one
that isn't is no crash's doing, and the mount refuses the volume (`fsck.oofs` reports it, and `-y` empties the
log). Replaying writes each home's latest copy to its place, with a barrier before and after; then the header
gets the next generation, which makes every transaction in the log old, and the log is empty; and a barrier
after the header, before the next generation writes over the log: else a crash could leave the old generation's
first transactions whole and the rest overwritten, and replay those older copies over the newer homes. A crash during a
replay replays again: the copies are whole sectors, so writing one twice does no harm. A driver empties the log
the same way (a *checkpoint*) when it fills, and at every unmount: a volume unmounted cleanly has an empty log. A
read-only mount, and `fsck.oofs` without `-y`, read the volume through the log's transactions and write nothing.

**Order.** A transaction needs no barrier of its own: one whose sectors didn't all reach the disk fails its CRC,
and with it every one after. Two orders need one, before the descriptor is written: a stream's bytes that the
transaction brings inside the stream's length (in blocks it allocated, or past the old length) are written first
and a barrier put after them; and after a transaction that freed blocks or shrank a stream, no stream's bytes
are brought inside a length (in new blocks or old) until a barrier has made that transaction durable: else a
crash that loses the free or the shrink gives the new bytes, zeros of a gap among them, to the stream that had
those places. A stream's bytes written over bytes it already had go straight to their
place, in no order with the transactions ([point 48](#open-in-version-0)).

## A new volume

What `mkfs.oofs` writes, so that F1's golden image can be checked against this spec. The order of the areas is
`mkfs.oofs`'s choice; this one is the suggested one:

| Blocks | What |
|---|---|
| 0 (to 2 at *B* = 512) | the boot area and the header |
| from the next | the bitmap, then the intent log |
| then | the extents tree: one node, its header node (`root` 0, `nodes` 1, map bit 0 set) |
| then | the catalog: two nodes, the header node and node 1, a leaf that is the root (`depth` 1, `records` 2) |
| the rest | free, but the last block, the alternate header |

The catalog's one leaf holds, in key order:

1. **the root folder:** key (0, empty): `00 00 00 00 00 00`; data `kind` 1, `id` 1, `entries` 0, `change` 1, the
   three dates the volume's `created`, all else 0; *C* 0. 106 bytes.
2. **its thread:** key (1, empty): `01 00 00 00 00 00`; data `kind` 3, `target_kind` 1, `parent` 0, `name_length` 0,
   pad. 16 bytes.

The header's `next_id` is 16, `file_count` and `folder_count` 0, `change` 1, `volume_flags` `CLEAN`.

## Record and node sizes

The design quotes a largest catalog leaf record of about 400 bytes and a typical one, with a 16-character name, of
about 140. From the layout above, with the record's 2-byte offset counted in the node:

| Record | Key *K* | Data | Case map *C* | Length | In a node, with its offset |
|---|---|---|---|---|---|
| File or folder, 255-character name | 260 | 100 | 32 | **392** | 394 |
| File or folder, 16 characters | 22 | 100 | 2 | **124** | 126 |
| File or folder, 8 characters | 14 | 100 | 2 | 116 | 118 |
| Thread, 255 characters | 6 | 264 | | 270 | 272 |
| Thread, 16 characters | 6 | 26 | | 32 | 34 |
| Catalog index record, 16 characters | 22 | 4 (child) | | 26 | 28 |
| Extents leaf record | 10 | 64 | | 74 | 76 |

The largest, 392, is the design's "about 400". The typical one is **124, not about 140**: the design counted a fixed
32-byte case map, and this layout keeps only the bytes the name needs (2 for 16 characters). With a fixed case map
it would be 154 ([point 10](#decided-at-f0)).

A node holds *N* − 18 bytes of records and their offsets (16 of descriptor, 2 for the free-space offset):

| Node size | 2 KiB | 4 KiB | 8 KiB |
|---|---|---|---|
| Largest records a node (the design: 5, 10, 20) | 5 | 10 | 20 |
| 16-character records a leaf, full | 16 | 32 | 64 |
| ... at 70% full (the design: ~10, ~20, ~40) | ~11 | ~22 | ~45 |
| Leaf reads to list a 200-file folder at 70% (the design: ~20, ~10, ~5) | ~18 | ~9 | ~5 |

A folder's threads don't sit among its entries (they are keyed by the entries' own IDs), so listing it reads only
the run of its records. At 100,000 files (100,000 records and 100,000 threads, about 16 MB of records) a 4 KiB
node's catalog has about 5,600 leaves and index nodes of about 100 children: depth 3, as the design says.

## The version rule

The header's `version` is the format's. **Version 1 is frozen:** every byte, field, value and rule this spec gives
stays as it is, and a later version is written as additions to it, never as a change to what a version 1 volume
holds or means.

**What a reader reads.** A driver or tool reads the versions it names, and refuses any other with an error that
names both; it never guesses, and nothing converts a volume in place.

- **A version above its own: refused,** read or written, even read-only. A later version may give a reserved
  byte, bit or value a meaning that this reader would misread, or destroy by writing it back as 0.
- **Version 0, the draft: refused.** Its images were declared disposable while it was a draft, and version 1
  doesn't read them, though the bytes would pass: a version 0 image is a draft's, not a frozen volume. To keep
  what one holds, copy its files off with the tools from before `format-1` and make the volume again. OODOS
  reports `E_BADFS`; `fsck.oofs` exits 8 (an operational error), `oofs` and `oofs-fuse` refuse to mount it.
- **A later reader that reads version 1 too** reads it as this spec says, and keeps a version 1 volume version 1:
  making a volume of a later version is `mkfs.oofs`'s choice (or a tool's that says it converts), never a side
  effect of mounting. Which versions a reader reads, it says (OODOS in its books and by the file group's
  interface version).

**What a later version may add, and how.**

- **Any change on disk is a new version number,** never a new meaning under 1: a field, record, item layout or
  structure added or widened; a reserved byte, bit or value given a meaning (`name_encoding` 1 for UTF-8, a
  reserved file ID, a flag bit, a record kind, a node check in the 4 bytes each node keeps for one); a rule
  loosened that a version 1 reader enforces. The new version's spec says what it adds over version 1.
- **Reserved stays 0 both ways** until a version gives it a meaning: a version 1 writer writes 0, a version 1
  reader refuses a volume where it isn't 0.
- **The start of the header doesn't move:** `magic` and `version` stay at `0x000`-`0x005` of the 512 bytes at
  byte 1024, with the CRC-32 at `0x1FC`, so that every reader, of any version, can find the version and refuse
  what it doesn't read.
- **The tables in [order.md](order.md) are part of the format:** a change to them changes every key, so it is a
  new version.
- **The structures' own version fields** (the attribute stream's `OOAT` and the intent log's `OOLG` and `OOTX`)
  are 0 in format version 1 and change only with the format's version.
- **Not a change to the format:** a registry code or extension added to [registry.md](registry.md) (it grows by
  additions only), an attribute-stream item under a tag not yet used (the items' values are opaque to the
  driver, and the stream's rules don't change), and anything in the drivers and tools that writes only what
  version 1 allows.

OO-Single ([single.md](single.md)) has its own version, apart from the volume's; this freeze is the volume's.

The golden images in `tests/golden/` hold the rule to the code: version 1's three, read clean and made again
byte for byte by every build; and version 0's three, kept as images every tool refuses, and as the proof that
version 1 is their layout with only the version changed.

## Decided at F0

The points this spec raised, each decided by the owner on 2026-12-03 as recommended ("as recommended"). The spec
above states each as a rule.

1. **Access dates.** `accessed` is kept and written only when it is older than `modified` or more than a day old
   (Linux's `relatime`), with a `noatime` mount option, and as the later of the time and `modified`, so that a
   clock behind a file's dates can't make every read a write. It costs a catalog write at most once a day a
   file, and `find -atime` and the GUI's "last opened" keep something to show.
2. **The names `.` and `..`** are refused (`EINVAL` to Linux, which never asks for them anyway): every path parser
   on OODOS and Linux gives them their meaning first, so a file with either name could never be opened by path.
3. **4 GiB files.** A stream's length is a `u32`, so a file is at most 2^32 − 1 bytes, and the FUSE driver
   answers a larger write or truncate with `EFBIG`. A 64-bit length would cost 4 bytes a record and 32-bit
   arithmetic's simplicity everywhere, for sizes the OO-1 and OO-2 never see.
4. **Extents in the record: 3 for the data, 1 for the attribute stream,** the design's 100 fixed bytes. A file
   written in one go is one extent; 3 covers a file that grew twice; an attribute stream is small.
5. **The thread record's form:** one kind for files and folders (with `target_kind`), holding the parent and the
   folded name but no case map, keyed (ID, empty name).
6. **The intent log's reserved size: 32 nodes** (128 KiB at 4 KiB nodes) by default and at least 16, made by
   `mkfs.oofs` and unused until F6. A split at depth 4 in both trees, logged as whole nodes, is about 16 nodes; 32
   leaves room for a rename's two folders. 0 is allowed in version 0 only for tiny test volumes.
7. **The volume name:** 1-63 characters and at most 63 UTF-8 bytes, Latin-1, under the file names' rules, kept as
   typed in the header and nowhere else (the root's key has an empty name).
8. **Finder info: 32 bytes,** opaque to the driver. It holds an icon position, a folder's window place and size,
   a view and a label, with room; the design's open question on whether icon positions live here stays open, and
   this size suits either answer.
9. **IDs are never reused.** When `next_id` would pass `0xFFFFFFFF`, making a file fails (`ENOSPC`); `fsck.oofs`
   may offer an offline renumbering. Reuse would break the promise that an alias's ID means one file.
10. **The case map's size** is ⌈*n* / 8⌉ rounded to even, at the record's end, not a fixed 32 bytes: a typical
    record is 124 bytes rather than 154, about 22 rather than 18 a 4 KiB leaf at 70%.
11. **The parent ID is kept once,** in the key, not again in the record's data. The design lists the parent among
    the record's fields; it is there, as the key's first four bytes.
12. **Checksums.** The volume header has a CRC-32 in version 0; node checks are decided at F6, with the power-cut
    harness's evidence, in the 4 bytes each node keeps for one. (F6 recommends none: [point 49](#open-in-version-0).)
13. **Dates are local time,** as FAT keeps them and as the machine's clock is set; the FUSE driver converts with
    the host's zone (`vfat`'s default).
14. **The order's choices** ([order.md](order.md)): `æ` after `å`, `ø` after `ö`, `ð` after `d`, `ß` after `s`, `þ`
    after `z`; `ª`, `º` and `µ` with the signs; superscript digits after their digits. **And the no-break space
    (`$A0`) and the soft hyphen (`$AD`) are refused in names,** as look-alikes ("refuse both"): 69 excluded codes,
    131 that a key can hold.
15. **The tree's depth limit is 16;** F2's balance rules have to meet it, which any rule keeping three records in
    a non-root index node does.
16. **Attribute stream tags:** unique, sorted, four printable bytes; tags with an upper-case first letter are
    OOFS's to assign (`ICON`, `CMNT`, `PREV`), others the applications'. The items' contents are F5's.

## Open in version 0

***Decided at F5*** (decided by the owner on 2026-12-03 as recommended):

17. **The registry and its rule** ([registry.md](registry.md)): a type, creator or class code holding an
    upper-case letter is assigned only by the registry ([`registry.txt`](registry.txt), a seed that grows by
    additions only); an all-lower-case code is free for private use and never registered; printable ASCII, no
    leading space, padded with spaces at the end; four spaces or four 0 bytes mean none. The extension table there
    gives a type only to a file that arrives without one. **Decided: as stated.** F5 builds to it: the table is
    generated into the library (`include/oofs_registry.h`, by `tools/check_registry.py --write`, which checks it is
    current), an extension's entry may name a creator too (none does yet), and `oofs-fuse` gives a file it makes
    the type its extension gives; point 42 adds the rename.
18. **The class table** ([registry.md, "The class table"](registry.md#the-class-table)): each type has exactly one
    class (`TEXT`, `IMAG`, `SOND`, `MOVI`, `ARCH`, `EXEC`, `DOCU`, `DATA`), so that a manifest's `OPENWITH` can name
    a class and the Finder can draw a generic icon by class. It lives in the desktop database, never in the catalog
    record. **Decided: as stated.** F5 builds to it: `tools/check_registry.py` checks that every type has exactly
    one registered class, and that registry.md's type table and class table say what `registry.txt` says. The
    library holds no class (a file system has no use for one); a manifest names one as `class:IMAG`, its checks
    F7's.

***Raised at F1*** (`liboofs`'s base, `mkfs.oofs`, `fsck.oofs`), decided by the owner on 2026-12-03 as recommended;
the code does what each says:

19. **"Tiny test volumes" and the log.** The log is 32 nodes, at least 16, and 0 "only on tiny test volumes",
    which aren't defined. **Recommend:** `mkfs.oofs` makes 32 nodes, or 16 when 32 would take more than an eighth
    of the volume, or none when 16 would; `-l` overrides. A non-zero `log_blocks` under 16 nodes' worth is refused
    at mount, and the mount checks above should say so (they omit it).
20. **Finding the alternate when the volume is shorter than its device.** The search rounds the device's end down
    to each *B*, so it misses an alternate when the volume stops short of the device by a block or more. **Recommend:**
    until the partition map says where a volume ends, a volume fills its device (`mkfs.oofs` takes no `-s` for a block
    device, and sizes an image file to the volume); and a copy found by the search counts only if its own
    `total_blocks` × *B* ends where it was found (F1 checks this).
21. **2 TiB.** The block devices take a 32-bit sector number (the design's), so a volume is at most 2^32 − 1 sectors
    whatever its *B*, though the header could name 2^32 − 1 blocks of 64 KiB. **Recommend:** say so here: a volume's
    length is at most 2^32 − 1 sectors of 512 bytes; the header check refuses more.
22. **Mounting a volume without CLEAN.** The spec doesn't say. **Recommend:** a driver mounts it (read-write too,
    unless DAMAGED or LOCKED), recounting `free_blocks` from the bitmap, until F6's harness says what more a crash
    needs; `fsck.oofs` reports it.
23. **Restoring the primary from the alternate.** The alternate's `next_id` may lag, and reusing an ID breaks
    point 9. **Recommend:** `fsck.oofs` restores the primary only once it reads the catalog (F2), taking `next_id`
    above every ID found and recounting the counters; F1 reads through the alternate and reports.
24. **When `fsck.oofs` sets CLEAN and `checked`.** Only once it checks the whole volume (the catalog's records and
    every stream's extents, F2-F3). **Recommend:** until then it neither sets CLEAN nor writes `checked`, so a volume
    left without CLEAN stays an error for F1's `fsck.oofs`, and a read-write mount and clean unmount clears it.
25. **`writer` on a new volume.** "Who last mounted it read-write": **recommend** that `mkfs.oofs` writes its own
    code (`OOFL`), so the field is never empty.

***Raised at F2*** (the catalog), decided by the owner on 2026-12-03 as recommended. F2 does what each recommends (point 26's catalog past 8 extents
was F3's: [point 32](#open-in-version-0)):

26. **Growing a tree.** The spec says a tree's length is its blocks and that the catalog's extents past 8 go in the
    extents tree, but not when or how a tree grows. **Recommend:** before a change, the driver makes sure the tree
    has a free node for every node the change could need (a split at each height and a new root, for each insert
    the change makes), so that it never runs out half way; if not, the tree grows from the bitmap by what is
    needed and at least 8 nodes, in whole nodes and whole blocks: its last extent extended in place if the blocks
    after it are free, else a new extent in the next unused slot of the header's 8; both copies of the header are
    written at once. A map node, when one is needed, is the first node of the stretch of the map it holds. A tree
    never shrinks in version 0, and a free node's bytes are undefined. A catalog that would need a ninth extent
    fails with `ENOSPC` until F3 builds the extents tree's records; the extents tree's own 8 are all it has, as
    the spec says.
27. **The balance rule** (the depth limit asks F2 for one). **Recommend, as F2's code does:** a node other than the
    root keeps at least (*N* − 18 − *R*) / 2 bytes of records and their offsets, *R* being the largest record at
    its height with its offset (394 in a catalog leaf, 266 in a catalog index node, 76 and 16 in the extents
    tree); a node that falls below merges with a neighbour under the same parent if both fit in one node, and
    otherwise the two share their records evenly by bytes; a split shares them evenly by bytes. So a non-root
    catalog index node holds at least 4 records even at 2 KiB, and a tree of 2²¹ nodes is under 16 deep. When the
    tree can't grow (the volume is full), a delete merges but doesn't share, so that a delete never needs a new
    node; a node may then stay under the minimum. The minimum is the driver's rule, not the format's: `fsck.oofs`
    doesn't check it, and a reader mustn't rely on it.
28. **The least key.** The leftmost index node at each height keeps the tree's least key as its first. F2 rewrites
    those keys in place when the least key changes, which needs the new key to be as long as the old: always true
    in OOFS (the catalog's least record is the root folder's, (0, empty), never removed; the extents tree's keys
    are all 10 bytes). **Recommend:** say so here, so that a later tree with variable keys knows to revisit it.
29. **A new folder's counter and dates.** The spec says what makes a change counter go up but not where a new
    folder's starts. **Recommend:** at 1, as `mkfs.oofs` starts the root's; a new file's or folder's three dates
    are the time it was made. A folder's `modified` and `change` move whenever an entry is added, removed or
    renamed (a change of case too), and the volume's `change` and `modified` on every change to the catalog.
30. **What "the whole volume" is at F2 (point 24), and what `-y` writes.** **Recommend, as F2's `fsck.oofs` does:**
    the headers, the bitmap against the reserved areas and the trees' extents, both trees (the map and its map
    nodes, every node's layout, the order, the links, every record found again by a search) and the catalog's
    records (each record's form, its thread and each thread's record, every parent a folder, each folder's
    `entries`, the volume's counts and `next_id`). A stream (a file's data, an attribute stream, a record in the
    extents tree) is F3's to check and, until then, an error. With `-y`, when no error is left, `fsck.oofs` sets
    CLEAN, clears DAMAGED and writes `checked`, in both copies, as a clean unmount would; it repairs `next_id`
    (to one past the highest ID), `file_count`, `folder_count` and `free_blocks` in the primary; a folder's wrong
    `entries` it reports and leaves.
31. **Restoring the primary (point 23), as built.** When the primary fails and the alternate passes, `fsck.oofs -y`
    restores the primary from the alternate once it has walked the catalog to its end (whatever else it found),
    with `next_id` one past the highest ID in the catalog if the alternate's is lower, `free_blocks`,
    `file_count` and `folder_count` recounted, and `change` up by one. **Recommend: as built.**


***Raised at F3*** (files), decided by the owner on 2026-12-03 as recommended. F3 does what each recommends:

32. **The catalog past the header's 8 extents, and the extents tree's 8** (point 26's "until F3"). **Recommend, as
    F3 builds it:** when the catalog's growth needs a ninth extent, the extents tree is first given room for one
    insert (its own growth can't then be taken from between the catalog's blocks), and the catalog's new run goes
    in an overflow record under (2, stream 0, position), lengthening the last one's last extent where the blocks
    meet, as a file's do. Finding a catalog node past the header's extents searches the extents tree, which never
    needs the catalog: its extents are the header's 8 and no more, as this spec says, so a change that would need
    its ninth fails with `ENOSPC`. To keep that limit away, the extents tree grows by at least its own size each
    time, where the catalog grows by what it needs and at least 8 nodes: even if every growth lands apart, a new
    volume's one-node extents tree reaches 576 nodes in its 8 extents, some 20,000 overflow records (160,000
    extents) at 4 KiB nodes and 70% full. A volume fragmented past that needs a larger first extents tree from
    `mkfs.oofs`, which version 0 can choose freely.
33. **The bytes past a stream's length** are "undefined, and written as 0". **Recommend:** say what F3 does
    ([extents and streams](#extents-and-streams), "No holes"): a reader never relies on them; a driver writes zeros
    there when it writes a block new to the stream, and zeroes them before a write past the end or a growing
    truncate brings them inside the length. Shrinking doesn't write them, so a truncate costs no data write; the
    zeros come when they are needed.
34. **A write on a full volume.** The spec doesn't say. **Recommend, as built:** a write that needs more blocks than
    are free writes what fits, to the end of the last block it got, sets the length there and returns the bytes
    written with `ENOSPC` (a short write, as POSIX's); a write that gets none changes nothing. A truncate that grows
    is all or nothing. The file is consistent either way, and `fsck.oofs` finds it so.
35. **What "the whole volume" is from F3 (points 24 and 30), and what `-y` repairs.** **Recommend, as built:** the
    whole volume is the headers, both trees, the catalog's records, every stream (its extents in the record or the
    header, its overflow records in order, its blocks exactly ⌈length / *B*⌉, every extent inside the volume),
    every overflow record's owner, and the bitmap as exactly the union of what owns each block (the reserved
    areas, the bitmap, the log, both trees, every stream), no block owned twice. Not checked: the log's contents
    (undefined until F6), an attribute stream's items (F5's) and the bytes past a length. `-y` repairs, besides
    F2's (the headers, the counts, `next_id`, CLEAN), and only when nothing else is wrong (so that what owns each
    block is known): a folder's `entries`, counted again; an overflow record no stream owns, deleted; a bitmap bit
    that nothing owns, cleared, and one that something owns, set; bits past the volume's end, cleared. A block
    owned twice, a stream that disagrees with its length, a broken overflow chain are reported and left.
36. **The order of a delete.** **Recommend, as built:** a file's record and thread go first, then its streams'
    blocks and overflow records. A crash between leaves leaked blocks and orphan overflow records, which
    `fsck.oofs -y` frees and deletes, never a record naming blocks that are free. F6's power-cut harness checks
    this and the other orders.
37. **Which dates and counters a stream's change moves.** "`modified`: the data's last change", and a folder's
    counter moves when a listing's field of an entry (its lengths among them) changes. **Recommend, as built:** a
    write or truncate that changes the data sets `modified`, clears `ARCHIVED`, and moves the parent folder's
    `change` and the volume's `change` and `modified` (one catalog write for the parent each call: a sector cache
    absorbs it); a change to the attribute stream does the same but for `modified`, which is the data's. A write of
    no bytes, or a truncate to the length the file has, changes nothing. The access date's rule is the spec's:
    written when `accessed` is older than `modified` (strictly: equal isn't older) or more than a day older than
    now, and only on a read-write mount without `noatime`.

***Raised at F4*** (`oofs-fuse`), decided by the owner on 2026-12-03 as recommended. F4 does what each recommends:

38. **What LOCKED forbids, and who enforces it.** [Flags](#flags) says a LOCKED record "can't be written,
    truncated, renamed, moved or deleted, nor its metadata changed but for this flag and `accessed`", and the design
    maps it to Linux's write bits (`chmod a-w` sets it, `chmod u+w` clears it). Linux's programs read a file
    without write bits as vfat's read-only attribute: git makes its objects 0444 and then renames them into place,
    `rm -f`, `tar` and every program run as root write, rename and remove such files, so a FUSE driver that refused
    them would break git and `make`. **Recommend:** the library enforces nothing for LOCKED (`oofs_set` changes a
    LOCKED record's fields like any other's), and each driver says what it forbids: `oofs-fuse` shows LOCKED as the
    write bits clear and leaves the refusal to the kernel's permission check (`default_permissions`), as vfat does,
    so a user who isn't root can't write a locked file, and a file made with no write bit (`open(O_CREAT, 0444)`)
    is made LOCKED; OODOS 2.x's driver gives LOCKED the full meaning above. This section's table then says "a driver
    for a system with permissions of its own maps it to them".
39. **A file unlinked while it is open.** POSIX keeps an unlinked file readable and writable until its last close;
    a catalog record can't be without a name, and the volume has no place for one. **Recommend, as built:**
    `oofs-fuse` moves such a file (unlinked, or replaced by a rename) into a folder at the root, `.oofs-orphans`,
    HIDDEN and SYSTEM, under its ID in hex, and removes it at its last close; it empties and removes the folder at
    every read-write mount (after a crash) and at unmount, hides it from the root's listing and refuses the name
    to a program (`EPERM`). `fsck.oofs` sees an ordinary folder. A later version might give the orphans a reserved
    ID (6 to 15) as their parent instead of a name, out of every listing; F6, with the intent log, is the place to
    decide. A rename over an existing file is two library calls (the target removed or orphaned, then the rename):
    one of the operations the design already gives the intent log.

***Raised at F5*** (metadata), decided by the owner on 2026-12-03 as recommended. F5 does what each recommends:

40. **The attribute stream's limits, and how a change is made.** F0 gave the stream's form but no limits, and
    nothing about how an item changes. **Recommend, as built:** an item's value at most 65,536 bytes, Linux's
    largest extended attribute (`XATTR_SIZE_MAX`), so that every item reaches Linux and every Linux value fits
    (`OOFS_EFBIG`, `E2BIG` to Linux, past it); at most 65,535 items, the count's range (`ENOSPC`); no limit on the
    stream but a stream's. Every call reads all the stream's item headers and refuses a stream that breaks a rule
    (`OOFS_ECORRUPT`, `EUCLEAN`), so no change builds on a damaged one. A set or remove rewrites the stream in place:
    it grows first (all or nothing on a full volume), the items after move a node buffer at a time, it shrinks
    last, and the record is written once at the end; removing the last item frees the stream. A crash in the middle
    leaves a stream `fsck.oofs` reports and `-y` drops (point 45): F6's harness decides whether that is enough. The
    format itself is F0's, unchanged: a volume F4 wrote reads the same, and the golden image's `CMNT` item with it.
41. **The backup date.** The design and F5's plan name a backup date, but the record has no field for one (a file
    record has no reserved bytes). **Recommend:** the attribute stream's item `BKUP`, 4 bytes, a date, shown to Linux
    as `user.oofs.backup`; most files never have one, so it costs nothing in the record, and `ARCHIVED` stays the
    backup tool's marker. Setting it clears `ARCHIVED`, as any item does, so a tool sets the date and then the
    flag. Should the owner want it in the record instead, version 0 can still grow the record's fixed bytes to 104
    (images are disposable).
42. **Types by extension: what an extension is, and a rename.** [registry.md](registry.md) says an extension never
    changes a type once a file has one ("renaming `NOTES.TXT` to `NOTES.DOC` keeps `TEXT`"). But Linux programs
    save through a temporary name and a rename (editors, `git`, `rsync`, compilers' outputs): the file arrives as
    `x.tmp`, gets `BINA`, and keeps it under its real name. **Recommend, as built:** a rename that changes the
    extension gives the new extension's type (and creator) only while the file's type and creator are still the
    ones its old name's extension gave (`BINA` and none for no extension); a type or creator anyone set is kept.
    `NOTES.TXT` to `NOTES.DOC` then becomes `BINA` (`DOC` has no entry), as it would arriving under that name. An
    extension is what follows the name's last `.`, when that isn't its first character (`.profile` has none), 1-8
    ASCII letters and digits, in any case. These are the library's helpers (`oofs_type_arrived`,
    `oofs_type_renamed`), which `oofs-fuse` calls; the library's create and rename set no type. A create through
    `oofs-fuse` is two catalog changes (the record, then its type), so the folder's counter moves twice; it is
    compared only for equality.
43. **`CUSTOM_ICON` and `ICON`.** "The attribute stream holds the icon" leaves open what keeps the two in step.
    **Recommend, as built:** `CUSTOM_ICON` is set only while the stream holds `ICON` (setting it otherwise is
    `OOFS_EINVAL`), removing `ICON` clears it, and `fsck.oofs` reports one without the other and `-y` clears the
    flag. Setting `ICON` doesn't set the flag: whether to show it is the GUI's choice.
44. **The extended attributes' forms** (oofs-fuse; the design names the attributes, not their values).
    **Recommend, as built:** `user.oofs.type` and `.creator`, four bytes as they are (fewer padded with spaces;
    none is no attribute); `.flags`, words separated by commas (`locked`, `hidden`, `system`, `bundle`,
    `customicon`, `archived`: the design's list and `ARCHIVED`); `.finder`, 32 bytes (fewer padded with zeros);
    `.crtime` and `.backup`, `YYYY-MM-DD HH:MM:SS` in the volume's own time, so that a copy between volumes is
    exact whatever the host's zone; `.a.TAG` for each item, the tag's trailing spaces left off; `.change`, a
    folder's counter in decimal, read only and read by name but not listed, so that `cp -a` and `tar` don't carry a
    counter that is the volume's own. A field with nothing in it (none, 0, all zeros) isn't listed, and is
    `ENODATA`. The list gives the items first and the flags last, so that a program copying them in order sets
    `CUSTOM_ICON` after `ICON` and `ARCHIVED` after the items (whose change would clear it); `tar` still loses
    `ARCHIVED`, as it writes a file's data after its attributes, which is the flag's rule working. Refusals:
    `ERANGE` for a short buffer, `E2BIG` past a field's size or an item's limit, `EINVAL` for a malformed value or
    tag, `ENOTSUP` for a `user.*` name the volume doesn't map and for every other namespace, `EPERM` for `.change`.
    The birth time isn't reported to Linux: libfuse 3.17 has no `statx` operation; `user.oofs.crtime` is the
    creation date until a libfuse that has one.
45. **What `fsck.oofs` checks of the attribute streams, and what `-y` repairs** (point 35 left the items to F5).
    **Recommend, as built:** on a volume otherwise sound, each stream's magic, version, count, tags (valid,
    ascending, unique), every item inside the stream and within the limit, every pad byte 0, no empty stream; and
    `CUSTOM_ICON` against `ICON`. `-y` sets a wrong count when all else is sound, clears `CUSTOM_ICON` without
    `ICON`, a reserved flag bit and `BUNDLE` on a file (the flags F2's walk reports; the others kept), and drops a
    stream that breaks any other rule (its length and extent set to 0 in the record, its blocks
    and overflow records then freed by the passes after, as any nobody owns): its bytes are unreadable to every
    driver, as `e2fsck` drops a bad extended attribute block. F5 also found that F3's `fsck.oofs` took the root's
    attribute stream's overflow records (ID 1, under 16) for orphans, which `-y` deleted; they are the root's now.

***Raised at F6*** (crash safety). Decided by the owner on 2026-12-03 as recommended. F6 does what each recommends:

46. **The intent log: whether, and its form.** The design gives F6 the log "if the harness shows it is needed", and
    the spec reserved its blocks. F6's power-cut harness (`tests/crash.c`: every write of seeded runs of the model's
    operations cut, the last write torn by sectors, and the writes since the last barrier reordered) found that
    ordered writes can't make OOFS safe: a node is several sectors, and a torn one loses records that were
    durable before the operation in flight (a split or a merge moves records between nodes that aren't written
    at once); a rename changes two records that may be in two nodes, each written once; and the bitmap's sector,
    the header and the trees' header records each change with the nodes. Against the F5 code, 39-100% of cuts per
    operation broke a rule (fsck errors beyond leaks, lost durable files, a volume that wouldn't mount), and a
    crash before a sync left the bitmap behind the records, which the next mount's recount took as the truth and
    gave owned blocks out again (a cross-link: data lost, the bug F4 saw as "fsck -y repairs the bitmap").
    **Recommend, as built:** a redo log of whole sectors, as this spec's [intent log](#the-intent-log) gives it:
    every library call that changes the volume is one transaction, and a group of calls (`oofs_begin`,
    `oofs_end`) is one; a sector written twice in a transaction is logged once; reads find the log's latest copy.
    It is as small as the harness needs: no undo records (a call that fails is undone by forgetting its sectors,
    since nothing was written in place), no per-record logging (whole sectors replay without knowing the trees),
    and no barrier per transaction (the CRC orders them). A transaction too large for the log fails with
    `ENOSPC` and changes nothing; one too large for what is left of it empties the log and is tried once more.
    The library keeps each log sector's home in the context: 512 × 4 bytes, so it uses at most the log's first 512
    sectors (the 65C816's 2 KiB). With the log, every one of the harness's cuts (some 60,000 in the long tier's
    first run) leaves a volume that mounts, that `fsck.oofs` finds clean but for CLEAN, and that holds a state the
    promise allows (point 48).
47. **An attribute stream's change, made safe.** F5 changed a stream in place (point 40): grown, items moved,
    shrunk; a crash in the middle left a stream `-y` drops, losing every item. In place can't be made atomic when
    the moved bytes aren't logged. **Recommend, as built:** a set or a remove writes the stream's new copy in a run
    of blocks of its own (the items before and after the change copied, the new item between), then frees the old
    copy and writes the record, in one transaction: a crash leaves the old stream or the new. The new copy is one
    extent, so it never needs an overflow record (whose key would be the old copy's); a volume with no free run
    that long refuses the change with `ENOSPC` though it has the blocks scattered (an item is at most 64 KiB and
    most streams are a few; a volume that fragmented is rare). Removing the last item frees the
    stream. A stream F5 left in the overflow tree reads as before, and its next change moves it to one run.
48. **The durability promise** (`include/oofs.h`, at `oofs_sync`). The spec and the design said nothing of what a
    driver promises after a crash. **Recommend, as built:** each call (and each group) is atomic; the calls are
    kept in order, so a crash keeps those up to some point; every call that returned before the last `oofs_sync`
    or unmount is kept; a stream's bytes written over bytes it had are not logged, so after a crash they may be
    the new bytes even if their call is lost (a sector at a time); appended bytes, the zeros of a gap and an
    attribute stream's new copy reach the disk before the change that makes them part of the stream, so a stream
    never shows bytes it wasn't given; a change too large for the log fails with `ENOSPC`. `oofs-fuse` maps
    `fsync` (of a file or a folder) to `oofs_sync`, and makes each request that is several library calls one group:
    a create with its type and lock, a rename over a file (the target removed or orphaned, the rename, the new
    name's type), an unlink that makes the orphan folder, and a `setattr` of a size with other fields. A volume
    with no log (point 19's tiny ones, and `-l 0`) has no promise: `fsck.oofs -y` repairs what a crash leaves, and
    `oofs-fuse` refuses to mount one read-write after a crash until `fsck.oofs -y` has (point 50).
49. **Node checks** (point 12). **Recommend: none in version 0;** the 4 bytes stay reserved, 0. The harness's
    evidence: every torn write is either in the log, where the CRC finds it, or a home written by a replay, which
    the next replay writes again; no cut left a node torn in place. A node check would catch only a disk's own
    silent damage, which a CRC per node finds but can't repair, at a node write's cost of a CRC over 4 KiB on the
    65C816. Should one come, it mustn't be a CRC-32C at a sector's end (the log's check would be blind to it, as
    the header's CRC-32 is to a header).
50. **A volume with no log, after a crash.** The library mounts it and recounts the free blocks from the bitmap,
    which a crash may have left behind the records: the cross-link point 46 names. **Recommend, as built:** the
    library mounts it as before (`fsck.oofs` and tests need it); `oofs-fuse` refuses a read-write mount of a volume
    that has no log and wasn't unmounted cleanly, and says to run `fsck.oofs -y` first or mount it `-o ro`.
51. **The orphan folder and the log** (point 39 left it to F6). With the log, the folder is made in the same
    transaction as the move into it, and a crash leaves it whole or not there; the next read-write mount empties
    it, as before. **Recommend:** keep the folder; a reserved ID as the orphans' parent would add nothing the log
    doesn't already give, and every driver and `fsck.oofs` would have to know it.
52. **`fsck.oofs` and the log.** **Recommend, as built:** `fsck.oofs` finds the log from the primary header; without
    `-y` it checks the volume as the next mount will see it (through the log's transactions, reporting how many)
    and writes nothing; with `-y` it replays them first, as a mount would, and says so. A log whose descriptor
    passes its CRC but names a sector it can't is reported, and `-y` empties it (its transactions lost; then the
    usual repairs). The log's blocks stay owned by the log in the bitmap; its contents are otherwise not checked
    (point 35's "the log's contents" now means this).
53. **What the log costs, and what would cut it.** Measured at F6 against F5's code: the harness's operations
    write about 25% more sectors and make about 80% more write calls (each call's sectors go to the log and then
    home at a checkpoint; a descriptor each); synced after each operation, 16% more sectors and 14% fewer
    barriers. Two costs show in time: a barrier before every transaction that appends (an `fsync` of the image
    under `oofs-fuse`), and a read's search of the log's homes (up to 512, one by one). Under `oofs-fuse` in the
    container, fsx took 13 s and building cc65 on a volume 496 s, against 5 s and 277 s at F4's last full run (the
    machine busier this time, so a rough figure); the model test's quick run 1.0 s rather than F5's 0.36, and its
    long run 376 s rather than 282 (no barriers there: the search). **Recommend:** (a) defer a
    descriptor that needs a barrier, and every one after it, to the next barrier the driver puts anyway (a sync,
    a checkpoint, a reuse of freed blocks): a barrier, the descriptors, a barrier. The promise is unchanged (a
    call is durable at the next `oofs_sync`), but the harness's allowed states then widen to the transactions
    since the barrier before last, a weaker check; (b) a small index of the log's homes (a 64-byte bitmap of
    home sectors modulo 512 would answer most reads "not in the log" at once). Both are the library's inside,
    not the format's; the owner decides whether F6's cost is worth them now or after F7.
    **F6b built (b),** as suggested: `log_index`, 64 bytes in the context (5,528 bytes on the host before, 5,592
    after), a bit for each home modulo 512, set as a home goes into the log and cleared only when the log is
    emptied, so a set bit means "search". A read of sectors whose bits are clear doesn't search; one that must
    searches from the log's end and stops when it has the latest copy of each. At worst (every bit set) it searches
    all 512 homes, as F6 did. Memory only, rebuilt at mount; the format, the order, the barriers and the promise
    are F6's, and the harness's writes, sectors and barriers per operation are the same to the decimal. Measured
    against F6, interleaved on one machine: the model test's searches of log_map fell to about a seventh (seven in
    ten reads past the least and greatest home need none); its quick run 1.60 s rather than 1.62 (sanitizers),
    its long run 338 and 350 s rather than 382 and 409. Under `oofs-fuse`: fsx 11 and 10 s rather than 15 and
    14, the cc65 build 458 and 432 s rather than 525 and 498. A diagnostic run of F6b with the image's barrier made a
    no-op (not a build anyone ships) took fsx 5 s and cc65 323 s: **the barriers are now the largest cost**, about
    a quarter of the build and half of fsx. The rest, against F4's 277 s, is the log's extra writes and the
    CRC-32C (computed a nibble at a time: half the model's quick run, a twelfth of its long). **Recommend next:**
    (a), deferred descriptors, still open; and, cheaper and outside the promise altogether, a CRC-32C table of a
    byte at a time (1 KiB of constants).
    **F6c built the table:** CRC-32C a byte at a time from 256 constants (1 KiB, read-only, checked in with its
    generator, `tools/gen_crc32c.py`, which checks it), the same function and results: the format, the order, the
    barriers and the promise are F6b's, and a volume with a live log is the same bytes from either. The library's
    objects grew by 948 bytes on the host (78,227 to 79,175). On the host the CRC-32C takes 1.8 ns a byte rather
    than 3.3. Measured against F6b, interleaved on one machine: the model test's quick run 1.23 s rather than 1.50
    (sanitizers; 0.66 rather than 0.89 at -Os), its long run 316 and 315 s rather than 347 and 331; the CRC-32C
    is now about a fifth of the quick run by gprof's count (two fifths before). Under `oofs-fuse` no difference
    shows: fsx 9-13 s either way, and four cc65 builds each, 420-583 s with F6c and 432-471 s with F6b, on a
    machine whose load went from 3 to 10 during them, so the spread is the machine's. **The barriers remain the
    largest cost** there; (a), deferred descriptors, is the next to cut them, still open.


***Raised at F7*** (`oofs`: OO-Single, the manifest, the bundle check). Decided by the owner on 2026-12-04 as recommended, `cp` within a volume
copying by pack and unpack (a new file, never a clone) with them. F7 built what each recommends; [single.md](single.md) gives the bytes and the rules:

54. **OO-Single's footer.** fs.md gives the order (data, metadata, a footer found from the end) but not the bytes.
    **Recommend, as built:** 32 bytes: `OOSG`, a `u16` version (0), a `u16` of flags, the data's and the
    metadata's lengths (`u32`s, as a stream's), a CRC-32C of each, a reserved `u32`, and a CRC-32C of the footer's
    first 28 bytes. The data's own CRC lets a reader refuse a damaged file before it writes anything; the
    footer's CRC tells a damaged footer from a file that isn't one.
55. **What travels.** **Recommend, as built:** the kind, flags, type, creator, created and modified dates and
    Finder info, in a fixed 60 bytes; the name as UTF-8 (the native Latin-1 name as `oofs-fuse` shows it), so that
    a Linux or Mac tool can read it; and the attribute stream byte for byte, so every item (the backup date's
    `BKUP` among them) travels with no list of what to keep. Not the ID, the parent, the access date, the counters
    or the extents. Unpacking sets the flags and dates last, so `ARCHIVED` and `modified` come back as packed.
56. **A reader and what it can't read.** **Recommend, as built:** a later version keeps the magic and the version
    at the start of the last 32 bytes; a reader refuses a version not its own, naming both (OO-Single follows the
    format's version rule until both are frozen). A bad CRC, a reserved bit or byte not 0, lengths that don't add
    up, a bad name or attribute stream: refused as damaged, saying where. The whole file is checked before anything
    is written, and a failure after (a full volume) removes what was made.
57. **A folder, and a bundle.** fs.md leaves open how a bundle is archived. **Recommend, as built:** no second
    format and no new type: a folder's OO-Single file holds its entries' OO-Single files, concatenated in name
    order, and is found from the end as a file is; `BUNDLE`, the type and the creator are the folder's metadata.
    IDs don't travel, so a bundle is the same wherever unpacked. A footer flag, `INNER`, marks an entry inside a
    folder's file: without it a folder's file cut at its first entry's end is a good OO-Single file. Its type
    is `OSGL` (registered at F5, extension `.OOS`; the brief's `.osg` would be a second extension for one type, so
    F7 kept `.OOS`).
58. **The manifest's grammar.** fs.md gives an example, not a grammar. **Recommend, as built:** a key and its value
    a line (lines at most 255 bytes, LF or CR LF), `;` to the line's end a comment, the key upper-case letters,
    digits and `_` (1-15, a letter first), the value's words split by spaces and tabs (at most 16); codes 1-4
    characters padded with spaces; pairs `name=value`; an unknown key ignored, so later keys can be added; a bad
    line reported by number and the rest read. The keys and what each value must be are in single.md.
59. **Where the manifest's parser lives.** **Recommend, as built:** in the library (`lib/manifest.c`, 1,462 bytes
    on the host at `-Os`; `lib/single.c`, the footer and metadata, 1,104): the Finder on the 65C816 reads a manifest too, and the parser allocates nothing and walks
    the caller's bytes in place with a fixed struct. What each value must be (the registry's codes, the files) is
    the check's, in the tool.
60. **The bundle check's rules.** **Recommend, as built:** single.md's list. An application bundle (type `APPL`)
    needs INFO with `NAME`, `CREATOR` and `COMMAND`, its creator INFO's, and `COMMAND.816` of type `X816`; a
    document bundle's INFO is optional. Codes in INFO with a capital must be registered, classes too
    (`class:IMAG`). A missing `.app` suffix and an unknown key are notes, not problems. `bundle -m` sets `BUNDLE`,
    `APPL` (or `-t`'s type) and INFO's creator, and refuses (changing nothing) where INFO gives none for an
    application.
61. **The registry's codes in C.** The check needs the registered classes, types and creators, which the library
    doesn't hold (point 18). **Recommend, as built:** `tools/check_registry.py --write` writes them to
    `include/oofs_registry_codes.h` beside the extension table, and its check fails when either is stale. Only
    the tool includes it; the library's size is unchanged.
62. **`LOCKED` and the tool.** **Recommend, as built:** `oofs rm`, `settype` and an overwriting `cp -f` refuse a
    `LOCKED` entry; `rm -f` removes it (the flag is the user's guard, not the system's); unpack restores `LOCKED`
    as packed, after the data.
63. **What OODOS 2.x will need of F7.** OO-Single's codec (`lib/single.c`) and the manifest's parser are the
    library's already. The walk (`cmd/osg.c`) is the tool's: it reads the archive backward, so it needs random
    access (a file on the card, not a serial stream, which wants a receive-to-file first), and the UTF-8 to
    Latin-1 names are `oofs-fuse`'s (`fuse/fmap.c`); a 2.x unpack wants both in the library, bounded, without
    recursion. The Finder's registration wants the registry's codes as a file on the card, not a C header.
