# OOFS's registry: types, creators, classes and extensions

***Decided*** (decided by the owner on 2026-12-03 as recommended; format version 0; [format.md, points 17 and 18](format.md#open-in-version-0)). The owner's
settled points it rests on (2026-12-03): types and creators are four bytes; a document opens with its creator, else
its type's owner (the application whose manifest declares it a DOCTYPE), else an application whose manifest lists
it under OPENWITH; and an extension only gives a type to a file that arrives without one.

The registry's data is [`registry.txt`](registry.txt), one entry a line, checked by
[`tools/check_registry.py`](../tools/check_registry.py). It is a **seed**: it grows by additions only, and an entry
once made keeps its code and its meaning.

## The codes

A type, a creator and a class are each a code of four bytes, the `char[4]` of
[format.md, "Types and creators"](format.md#types-and-creators), compared as a `u32` for equality only.

- **The characters:** printable ASCII, `$20`-`$7E`. The first is not a space; a code shorter than four characters
  is padded with spaces at its end (`ZIP `), as the classic Mac's codes were. No space comes before a character
  that isn't one.
- **Registered or private.** A code that holds an upper-case letter (`A`-`Z`) is **assigned only by this registry**.
  A code with no upper-case letter (all lower case, digits or signs: `mydb`, `x3d1`) is **free for anyone's private
  use**, and is never registered, so a private code can never collide with an assigned one.
- **None.** A code of four spaces or four 0 bytes means none, or unknown: a file with no type, an application
  with no creator code. A driver writes four 0 bytes; it reads both as none.

A driver doesn't police these rules on the volume: any four bytes are kept as they are. The rules are for who
assigns codes; `oofs settype` and the FUSE driver's `user.oofs.type` warn on a code that breaks them.

## How a file gets its type

1. **Given:** whoever makes the file sets its type and creator (an application saving its document, `oofs
   settype`, `setfattr`).
2. **By extension, when it arrives without one:** a file copied in from Linux, a PC or a CP/M volume, with no type,
   gets the type of its extension from the registry's `ext` entries, matched without regard to case. Its creator
   stays none, unless the extension's entry names one. The extension is what follows the name's last `.`, when
   that isn't its first character (`.profile` has none): 1-8 ASCII letters and digits.
3. **Otherwise** `BINA`, data of no known type.

***Decided at F5*** (decided by the owner on 2026-12-03 as recommended; [format.md, point 42](format.md#open-in-version-0)): a rename that changes the extension gives
the new extension's type only while the file's type and creator are still the ones its old name's extension gave
(`BINA` and none, for a name without one): a file saved through a temporary name (`x.tmp`, renamed to `x.txt`) gets
`TEXT`, as it would have arriving under its own name. A type or creator anyone set is never changed by a rename:
renaming a file given `mydb` to `NOTES.TXT` keeps `mydb`. (`NOTES.TXT` renamed `NOTES.DOC` becomes `BINA`, since
`DOC` has no entry.) The library's helpers do it (`oofs_type_arrived`, `oofs_type_renamed`); `oofs-fuse` calls them.

## Folders and bundles

A folder's type and creator are none, unless it is a bundle. An application bundle has type `APPL` and its
application's creator; a document bundle has the document's type and the creator of the application that made it.
The executable inside an application bundle is `X816`.

## The seed

**Classes** (the class table below says why each exists): `TEXT` `IMAG` `SOND` `MOVI` `ARCH` `EXEC` `DOCU` `DATA`.

**Types:**

| Type | Class | What |
|---|---|---|
| `TEXT` | `TEXT` | plain text, Latin-1 |
| `APPL` | `EXEC` | an application bundle (the bundle folder's own type) |
| `X816` | `EXEC` | a native 65C816 executable for OODOS 2.x |
| `OCOM` | `EXEC` | an OODOS 1.x `.COM` program, run in the 1.x box |
| `OPRL` | `EXEC` | an OODOS 1.x `.PRL` program, run in the 1.x box |
| `BASC` | `DOCU` | a GW-BASIC program |
| `SIDF` | `SOND` | a SID tune |
| `MODF` | `SOND` | a tracker module |
| `PLST` | `DOCU` | an OO-Amp playlist |
| `WAVF` | `SOND` | sampled audio, WAV |
| `MP3F` | `SOND` | compressed audio, MP3 |
| `JPEG` | `IMAG` | a JPEG picture |
| `PNGf` | `IMAG` | a PNG picture |
| `ZIP ` | `ARCH` | a ZIP archive |
| `OSGL` | `ARCH` | an OO-Single file, a native file packed for transfer |
| `BINA` | `DATA` | data of no known type |

**Creators:** `OODS` OODOS (the system, its shell, Finder and tools), `OAMP` OO-Amp, `GWBA` GW-BASIC, `STAX` One Off
Stax.

**Extensions:** `TXT` `MD` `ASM` `S` `INC` `C` `H` to `TEXT`; `COM` to `OCOM`; `PRL` to `OPRL`; `816` to `X816`;
`BAS` to `BASC`; `SID` to `SIDF`; `MOD` to `MODF`; `PLS` to `PLST`; `WAV` to `WAVF`; `MP3` to `MP3F`; `JPG` and `JPEG`
to `JPEG`; `PNG` to `PNGf`; `ZIP` to `ZIP `; `OOS` to `OSGL`; `BIN` to `BINA`. An extension is 1-8 letters or digits,
kept in upper case.

## The class table

***Decided at F5*** (decided by the owner on 2026-12-03 as recommended). Each type has exactly one class, a four-character code of the
registry's. A class lets a manifest's `OPENWITH` name a whole kind ("opens any picture": `OPENWITH = class:IMAG`,
say, its syntax F5's) and lets the Finder draw a generic icon for a type it has no icon for. The table lives in the
desktop database, built from the registry; it is never in the catalog record, which keeps only the type.

| Class | What | Why it is a class of its own |
|---|---|---|
| `TEXT` | plain text | any editor opens any of it: the widest `OPENWITH` there is |
| `IMAG` | still pictures | a viewer or paint program opens every format it decodes, and the Finder shows a picture icon |
| `SOND` | sound, sampled or sequenced | a player (OO-Amp) opens SIDs, modules and samples alike; one class keeps "opens any sound" one line |
| `MOVI` | moving pictures | a separate player and icon from pictures and sound; no type yet, kept so the set needn't change |
| `ARCH` | packed files | opened by unpacking, whatever the format; the Finder offers "unpack" rather than "open" |
| `EXEC` | code the system runs | the Finder runs it rather than opening it with something |
| `DOCU` | an application's own document | opened by its creator or type's owner only; no generic application opens it |
| `DATA` | no known form | nothing opens it by default; a hex viewer may list the class |

## What the check proves

`python3 -I tools/check_registry.py [registry.txt]` fails (exit status 1, each broken rule named) unless every
code is four printable ASCII characters with no leading or inner space and holds an upper-case letter; no code is
registered twice within its kind; every type has exactly one class, and that class is registered; every class,
type and creator has a description; and every extension is 1-8 upper-case letters or digits, given once, mapping
to a registered type, and to a registered creator where its entry names one. Without a file named, it also checks
this page against `registry.txt` (the seed's classes, its type table with each type's class, its creators and
extensions, and the class table: each class once) and that `include/oofs_registry.h`, the extension table the
library takes, and `include/oofs_registry_codes.h`, the registered classes, types (each with its class) and creators that
`oofs bundle` checks a manifest against (F7), are what `python3 -I tools/check_registry.py --write` writes from
`registry.txt`.
