# OO-Single, the manifest and the bundle check

***Decided at F7*** ([format.md, points 54-63](format.md#open-in-version-0)), by the owner on 2026-12-04 as recommended. The design
record is oodos's [hw/future/fs.md](https://github.com/jeffersonjhunt/oodos/blob/dd33f9813d166f236aaac80e2c6134e8dec27a6b/hw/future/fs.md), sections
"Bundles", "The manifest" and "OO-Single: the transfer format"; this page gives their bytes and rules as F7 built
them. The code is `lib/single.c` (the footer and the metadata), `lib/manifest.c` (the manifest's parser),
`cmd/osg.c` (pack and unpack), `cmd/bundle.c` (the bundle check) and `cmd/oofs.c` (the command).

Contents: [OO-Single](#oo-single), [its footer](#the-footer), [its metadata](#the-metadata),
[a folder](#a-folder-and-a-bundle), [a reader's rules](#a-readers-rules), [the manifest](#the-manifest),
[the bundle check](#the-bundle-check).

The conventions are [format.md's](format.md#conventions): little-endian, `char[n]` kept in order, offsets from the
structure's start, reserved bytes 0 and refused when they aren't.

## OO-Single

A file or folder of an OOFS volume, packed for travel as one file of bytes (over serial, the network card, onto a
PC), so that its type, creator, flags, dates, Finder info and attribute stream go with it:

| Part | Bytes | What |
|---|---|---|
| data | *D* | a file's data, as it is; a folder's entries ([below](#a-folder-and-a-bundle)) |
| metadata | *M* | the catalog record's fields, the name and the attribute stream |
| footer | 32 | at the very end: the magic, the version and the lengths, found as a ZIP's end record is |

**The data first:** a tool that knows nothing of OO-Single finds a file's data at the front, whole; cut the last
*M* + 32 bytes and it is the file. A reader finds the footer at the file's last 32 bytes, and the rest from its
lengths. Its type is `OSGL` (registered at F5, its extension `.OOS`); a folder's OO-Single is `OSGL` too.

### The footer

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `char[4]` | `magic` | `OOSG` |
| 4 | `u16` | `version` | 0 |
| 6 | `u16` | `flags` | bit 0, `INNER`: an entry inside a folder's OO-Single file (0 at a file's top); bits 1-15 reserved |
| 8 | `u32` | `data_length` | *D* |
| 12 | `u32` | `meta_length` | *M*: at least 60 |
| 16 | `u32` | `data_crc` | CRC-32C of the data |
| 20 | `u32` | `meta_crc` | CRC-32C of the metadata |
| 24 | `u32` | | reserved |
| 28 | `u32` | `crc` | CRC-32C of bytes 0-27 |

The CRC is the intent log's ([format.md](format.md#the-intent-log)): CRC-32C, reflected, started and ended with
`0xFFFFFFFF`. An entry is exactly *D* + *M* + 32 bytes. *D* and *M* are `u32`s, as a stream's length is: a file
is at most 4 GiB − 1 bytes (format.md, point 3), and a folder whose entries pack to more can't be packed.

A later version keeps the footer's first 6 bytes (the magic and the version) 32 bytes from the end, whatever else
it changes, so that a reader of this version can say which version it was given.

### The metadata

| Offset | Width | Field | Meaning |
|---|---|---|---|
| 0 | `u16` | `kind` | 1 a folder, 2 a file, as the catalog record's |
| 2 | `u16` | `flags` | the record's [flags](format.md#flags): known bits only, `BUNDLE` a folder's only |
| 4 | `char[4]` | `type` | as the record's |
| 8 | `char[4]` | `creator` | |
| 12 | `u32` | `created` | a [date](format.md#dates), or 0 |
| 16 | `u32` | `modified` | |
| 20 | 32 | `finder` | Finder info, as the record's |
| 52 | `u16` | `name_length` | *n*: the name's bytes, 1-510 |
| 54 | `u16` | | reserved |
| 56 | `u32` | `attr_length` | *A*: the attribute stream's bytes; 0 none |
| 60 | `u8[n]` | `name` | the name, UTF-8: the volume's Latin-1 name as `oofs-fuse` shows it to Linux |
| 60 + *n* | 0 or 1 | pad | a 0 byte when *n* is odd |
| 60 + *n* + pad | `u8[A]` | `attr` | the [attribute stream](format.md#the-attribute-stream), its bytes as the volume keeps them: `OOAT`, version, count, the items in order |

*M* = 60 + *n* + pad + *A*, exactly. The name is one name, never a path: a reader refuses one that, as Latin-1,
breaks the volume's name rules ([order.md](order.md): an excluded code, `/`, `:`, `.` or `..`, more than 255
characters). The attribute stream keeps every rule of the volume's (the magic, version 0, the count, the tags valid
and in order, each item at most 65,536 bytes, the pads 0), and with it every item travels: `CMNT`, `ICON`, `PREV`,
`BKUP` (the backup date, point 41), an application's. `CUSTOM_ICON` in `flags` needs an `ICON` item.

**What doesn't travel:** the ID (a new one is given: an alias's ID means one file on one volume), the parent (an
entry goes where it is unpacked), the access date (the reading machine's, not the file's), the change counters and
a folder's `entries` (the volume's own), and the extents.

**When unpacked,** an entry is made, its data written (or its entries unpacked), then its items set, and last its
fields, the flags among them: so `CUSTOM_ICON` comes after its `ICON`, `ARCHIVED` after every change that would
clear it, `modified` after the data's writes, and a folder's dates and `BUNDLE` after its entries.

### A folder, and a bundle

A folder's data is its entries' OO-Single files, one after another, in the folder's name order; each is a whole
entry (a file, or a folder with its own entries), its footer marked `INNER`. A reader finds them from the end of
the folder's data: the last entry's footer is in the data's last 32 bytes, and it ends where the one after it
begins, back to the data's start, which the first entry must begin exactly.

A bundle is a folder: its `BUNDLE` flag, type and creator are in its own metadata, and its entries carry no IDs,
only names, so a bundle unpacked anywhere is the same bundle (the design's "a moved application stays registered"
is by ID on one volume; a copy is a new bundle, registered again). `pack` of a volume's root names it as the volume.

`INNER` is what tells a file cut short at one of its entries' ends from that entry alone: without it, the first
bytes of a folder's file up to its first entry's end are a good OO-Single file. A reader refuses an `INNER` footer
at a file's end ("cut short") and an entry without `INNER` inside a folder's.

### A reader's rules

- **No magic** in the last 32 bytes: not an OO-Single file (or one cut short); refused.
- **Another version:** refused, naming it and the version the reader reads. Until OO-Single is frozen with the
  format's version 1, a reader reads its own version only, exactly, as for volumes ([the version
  rule](format.md#the-version-rule)).
- **A bad CRC, a reserved bit or byte not 0, lengths that don't add up, a name no volume can hold, an attribute
  stream that breaks a rule, a flag that can't be:** damaged; refused, saying where.
- **Folders nested deeper than 64:** refused (`oofs`'s bound; a reader may choose its own, at least 64).
- **The whole file is checked before anything is written:** every footer, length, CRC, name and attribute stream
  of every entry. A damaged or hostile file changes nothing. Entries are made one name at a time, each inside the
  folder made for the one above it, so nothing is written outside the target. A failure after the check (a full
  volume, a name already there, twice in a folder in any case) removes what the unpack made.

## The manifest

A bundle's `INFO` file: plain text, a key and its value a line, read when an application is registered, and
written by hand as easily as by a tool. fs.md's example is a manifest:

```
NAME      = OO-Amp
CREATOR   = OAMP
VERSION   = 1.2
REQUIRES  = 65816, OODOS 2.0

DOCTYPE   = SIDF  ext=SID  icon=2  role=viewer
OPENWITH  = MP3F  WAVF                           ; opens these too, not as their owner
PREVIEW   = SIDF  module=PREVIEW.816
TRANSLATE = MODF -> WAVF  module=RENDER.816
COMMAND   = OOAMP
```

**The grammar:**

```
manifest = { line }                      lines end with LF or CR LF; the last may have no end
line     = blank | comment | entry       at most 255 bytes, its end not counted
blank    = { ' ' | TAB }
comment  = blank ';' { any }             ';' to the line's end, here or after an entry
entry    = blank key blank '=' blank value blank [ comment ]
key      = 'A'-'Z' { 'A'-'Z' | '0'-'9' | '_' }       1-15 characters
value    = word { ( ' ' | TAB ) { ' ' | TAB } word }     1-16 words
word     = 1 or more bytes, none a space, a tab or ';'
```

The text is Latin-1 (ASCII in practice); no byte below `$20` but the tab, and not `$7F`. A line that breaks the
grammar is reported with its number, and the reader goes on to the next. **A key the format doesn't name** is
ignored by every reader (and the check notes it), so that a later version may add one (fs.md reserves background
helpers). **A code** in a value (a type, a creator, a class) is 1-4 printable characters, padded with spaces: `ZIP`
is `'ZIP '`. **A pair** is a word `name=value`.

**The keys:**

| Key | Value | Times |
|---|---|---|
| `NAME` | the application's name, as shown: the rest of the line | once; an application's needs one |
| `CREATOR` | its creator code | once; an application's needs one |
| `VERSION` | numbers separated by dots: `1.2`, `1.2.3` | at most once |
| `REQUIRES` | requirements separated by commas: `65816, OODOS 2.0` | any |
| `DOCTYPE` | a type it owns, then pairs: `ext=EXT` (1-8 letters or digits; any number), `icon=N` (0-255, its icon in the bundle's `ICONS`), `role=editor` or `role=viewer` (exactly one) | once a type |
| `OPENWITH` | types it opens but doesn't own, and classes as `class:IMAG` | any |
| `PREVIEW` | a type, and `module=FILE` | any |
| `TRANSLATE` | a type, `->`, a type, and `module=FILE` | any |
| `COMMAND` | the shell's name for it, 1-8 letters or digits; its executable is `COMMAND.816` in the bundle | once; an application's needs one |

`FILE` is a path inside the bundle, names separated by `/`, never `.`, `..` or a leading `/`.

**The parser** is the library's ([`lib/manifest.c`](../lib/manifest.c), `oofs_mf_next`): it walks the caller's
bytes a line at a time, allocates nothing, recurses not at all, and gives each entry its key, its value and its
words by offset in a fixed struct (16 words of a 255-byte line), so that the Finder on the 65C816 reads a
manifest in place. It knows the grammar and the keys' names; what each value must be is the reader's (the check
below).

## The bundle check

`oofs bundle PATH` reads a bundle and reports every problem it finds, each on a line of its own (with INFO's line
number where there is one), and notes that aren't problems; it changes nothing, and exits 4 when there are
problems. `oofs bundle -m` first makes the folder a bundle: `BUNDLE`, the type `APPL` (or `-t TYPE`, a document
bundle's), and the creator INFO's `CREATOR` names.

An **application bundle** is one of type `APPL`; any other bundle is a **document bundle**, whose INFO is
optional (checked if there). The problems:

- **The folder:** not a folder; `BUNDLE` not set; no type; an application's with no creator; a type or creator
  that breaks the registry's rules or, holding a capital, isn't registered ([registry.md](registry.md)); the
  folder's creator not INFO's `CREATOR`.
- **INFO:** missing (an application's); a folder; over 16 KiB; a line that breaks the grammar.
- **The keys:** `NAME`, `CREATOR` or `COMMAND` missing from an application's INFO; `NAME`, `CREATOR`, `VERSION`
  or `COMMAND` given twice; `CREATOR` not one code, or unregistered; `VERSION` not numbers and dots; an empty
  requirement in `REQUIRES`.
- **Codes against the registry:** every type in `DOCTYPE`, `OPENWITH`, `PREVIEW` and `TRANSLATE`, and every
  `class:` in `OPENWITH`, registered if it holds a capital (a private, all-lower-case code is anyone's).
- **`DOCTYPE`:** a type given twice; an extension that isn't 1-8 letters or digits, or that the registry gives to
  another type; an icon that isn't 0-255; not exactly one role, `editor` or `viewer`; a word that isn't one of
  the three pairs.
- **The files:** `COMMAND`'s `COMMAND.816` missing, a folder, empty, or not of type `X816`; a module (`PREVIEW`,
  `TRANSLATE`) not a path inside the bundle, missing, a folder, or not `X816`; an `icon=` and no `ICONS` file.

The notes: a key this version doesn't know (ignored); an application bundle whose name doesn't end `.app`.

The check takes the registry's codes from `include/oofs_registry_codes.h`, generated from
[`registry.txt`](registry.txt) by `tools/check_registry.py --write` (which checks it is current). The icons' count
isn't checked: the icon format is the design's open question, so only `ICONS`' being there is.
