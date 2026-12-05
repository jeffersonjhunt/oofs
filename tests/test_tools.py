#!/usr/bin/env python3
"""mkfs.oofs and fsck.oofs, end to end: volumes at several sizes and block sizes made and checked clean; damaged
images caught with the right exit code, and -y repairing what it may; the golden image read.

    python3 -I tests/test_tools.py --bin build/rel

Standard library only. Images go in a temporary directory (TMPDIR), the large ones sparse.
"""

import argparse
import gzip
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GOLDEN = os.path.join(ROOT, "tests", "golden", "v1-1m.oofs.gz")
GOLDEN_CAT = os.path.join(ROOT, "tests", "golden", "v1-cat-1m.oofs.gz")
GOLDEN_FILES = os.path.join(ROOT, "tests", "golden", "v1-files-1m.oofs.gz")
# version 0's, the draft's: kept as images every tool refuses (spec/format.md, "The version rule"), and as the proof
# that version 1 is their layout with only the version changed
GOLDEN_V0 = {GOLDEN: "v0-1m.oofs.gz", GOLDEN_CAT: "v0-cat-1m.oofs.gz", GOLDEN_FILES: "v0-files-1m.oofs.gz"}

failures = []
count = 0


def check(cond, what):
    global count
    count += 1
    if not cond:
        failures.append(what)
        print("FAIL:", what)


class Tools:
    def __init__(self, bindir, tmp):
        self.mkfs_bin = os.path.join(bindir, "mkfs.oofs")
        self.fsck_bin = os.path.join(bindir, "fsck.oofs")
        self.golden_bin = os.path.join(bindir, "golden")
        self.tmp = tmp

    def mkfs(self, path, *args):
        return subprocess.run([self.mkfs_bin, "-q", *args, path], capture_output=True, text=True)

    def fsck(self, path, *args):
        return subprocess.run([self.fsck_bin, *args, path], capture_output=True, text=True)

    def path(self, name):
        return os.path.join(self.tmp, name)


# ---- the header, by the spec's offsets ----

HDR = 1024


def read_at(path, off, n):
    with open(path, "rb") as f:
        f.seek(off)
        return f.read(n)


def write_at(path, off, data):
    with open(path, "r+b") as f:
        f.seek(off)
        f.write(data)


def header(path, off=HDR):
    return bytearray(read_at(path, off, 512))


def put_header(path, h, off=HDR, crc=True):
    if crc:
        struct.pack_into("<I", h, 0x1FC, zlib.crc32(bytes(h[:0x1FC])))
    write_at(path, off, bytes(h))


def alt_offset(path):
    h = header(path)
    total, bshift = struct.unpack_from("<I", h, 0x0C)[0], h[6]
    return (total << bshift) - 512


def u32(h, off):
    return struct.unpack_from("<I", h, off)[0]


def sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


# ---- the tests ----

def test_sizes(t):
    """mkfs then fsck clean, at several sizes and block and node sizes."""
    cases = [
        # (size, extra args, expected block size or None)
        ("64K", [], 1024),                          # tiny: no room for a log
        ("200K", ["-b", "512", "-n", "2048"], 512),
        ("1M", [], 1024),
        ("1500K", [], 1024),                        # not a multiple of 64 KiB
        (str(64 * 1024 * 1024 - 1024), [], 1024),   # just under the 64 MiB switch
        ("64M", [], 4096),                          # at it
        (str(64 * 1024 * 1024 + 4096), [], 4096),   # just over
        ("5G", [], 4096),                           # past 2^32 bytes, sparse
        ("8M", ["-b", "512"], 512),
        ("8M", ["-b", "2048"], 2048),
        ("8M", ["-b", "8192"], 8192),
        ("8M", ["-b", "16K", "-n", "8192"], 16384),
        ("8M", ["-b", "32K", "-n", "2048"], 32768),
        ("8M", ["-b", "64K"], 65536),
        ("8M", ["-n", "8192", "-l", "16"], 1024),
    ]
    for size, extra, bsize in cases:
        p = t.path("size.img")
        if os.path.exists(p):
            os.unlink(p)
        r = t.mkfs(p, "-s", size, *extra)
        check(r.returncode == 0, f"mkfs -s {size} {extra}: {r.stderr.strip()}")
        if r.returncode:
            continue
        h = header(p)
        check(1 << h[6] == bsize, f"mkfs -s {size} {extra}: block size {1 << h[6]}, not {bsize}")
        r = t.fsck(p)
        check(r.returncode == 0, f"fsck after mkfs -s {size} {extra}: {r.returncode} {r.stdout.strip()}")
        os.unlink(p)


def test_mkfs_refuses(t):
    p = t.path("refuse.img")
    for args, what in [
        (["-s", "1M", "-L", "a:b"], "a name with ':'"),
        (["-s", "1M", "-L", "x" * 64], "a 64-character name"),
        (["-s", "1M", "-L", "é" * 32], "a name of 64 UTF-8 bytes"),
        (["-s", "1M", "-L", "."], "the name '.'"),
        (["-s", "1M", "-L", "Ā"], "a name past Latin-1"),
        (["-s", "1M", "-L", "a b"], "a no-break space"),
        (["-s", "1M", "-b", "3000"], "a block size not a power of two"),
        (["-s", "1M", "-b", "128K"], "a block size over 64 KiB"),
        (["-s", "1M", "-n", "1024"], "a node size of 1 KiB"),
        (["-s", "1M", "-l", "8"], "a log under 16 nodes"),
        (["-s", "12K"], "a volume too small for its structures"),
    ]:
        if os.path.exists(p):
            os.unlink(p)
        r = t.mkfs(p, *args)
        check(r.returncode != 0, f"mkfs refuses {what}")
    if os.path.exists(p):
        os.unlink(p)
    r = t.mkfs(p, "-s", "1M", "-L", "Été 63")
    check(r.returncode == 0 and bytes(header(p)[0xD0:0xD8]) == b"\x06\xc9t\xe9 63\x00", "a Latin-1 name kept")


def fresh(t, base, name):
    p = t.path(name)
    shutil.copyfile(base, p)
    return p


def expect(t, p, code, what, *args):
    r = t.fsck(p, *args)
    check(r.returncode == code, f"{what}: fsck {' '.join(args)} exit {r.returncode}, not {code}\n{r.stdout}{r.stderr}")
    return r


def test_damage(t):
    base = t.path("base.img")
    r = t.mkfs(base, "-s", "1500K", "-L", "Base")
    check(r.returncode == 0, "mkfs base")
    alt = alt_offset(base)

    # Each primary header field: the primary fails and the alternate is read (exit 4); -y restores the primary
    # from the alternate once the catalog has been read (point 23), and the volume is clean after.
    fields = [
        (0x000, b"XOFS", "magic"),
        (0x006, b"\x08", "block_shift"),
        (0x007, b"\x0e", "node_shift"),
        (0x008, b"\x01", "name_encoding"),
        (0x009, b"\x01", "copy"),
        (0x00A, b"\x09\x00", "a reserved flag bit"),
        (0x00C, struct.pack("<I", 10), "total_blocks too small"),
        (0x00C, struct.pack("<I", 1501), "total_blocks past the device"),
        (0x010, struct.pack("<I", 1501), "free_blocks over total"),
        (0x014, struct.pack("<I", 15), "next_id under 16"),
        (0x034, b"\x01", "the reserved u32"),
        (0x038, struct.pack("<I", 1), "bitmap_start over the header"),
        (0x03C, struct.pack("<I", 2), "bitmap_blocks"),
        (0x044, struct.pack("<I", 1), "log_blocks under 16 nodes"),
        (0x048, struct.pack("<I", 4096 + 1024), "extents_length"),
        (0x04C, struct.pack("<I", 3), "the extents tree over the log"),
        (0x08C, struct.pack("<I", 4096), "catalog_length"),
        (0x094, struct.pack("<I", 2000), "a catalog extent past the end"),
        (0x0D0, b"\x00", "name_length 0"),
        (0x0D1, b":", "an excluded code in the name"),
        (0x0E0, b"x", "a byte past the name"),
        (0x150, b"\x01", "a reserved byte"),
    ]
    for off, data, what in fields:
        p = fresh(t, base, "f.img")
        h = header(p)
        h[off:off + len(data)] = data
        put_header(p, h)
        r = expect(t, p, 4, f"primary {what}", "-n")
        check("alternate header" in r.stdout and "reading the volume through it" in r.stdout,
              f"primary {what}: the alternate read")
        r = expect(t, p, 1, f"primary {what}", "-y")
        check("primary header restored from the alternate" in r.stdout, f"primary {what}: restored")
        expect(t, p, 0, f"after restoring the primary ({what})", "-n")

    # The version: another version's volume is an operational error, naming both; a later one (2) and the
    # draft's (0) alike, the draft's with a word on what to do.
    for v in (2, 0):
        p = fresh(t, base, "f.img")
        for off in (HDR, alt):
            h = header(p, off)
            struct.pack_into("<H", h, 4, v)
            put_header(p, h, off)
        r = expect(t, p, 8, f"version {v} in both copies", "-n")
        check(f"version {v}; this is version 1" in r.stdout, f"version {v}: the message names both")
        check(("the draft before the format froze" in r.stdout) == (v == 0), f"version {v}: the draft's word")
        expect(t, p, 8, f"version {v} in both copies, -y", "-y")
        check(header(p)[4:6] == bytes([v, 0]), f"version {v}: -y writes nothing")

    # A CRC: the primary's.
    p = fresh(t, base, "f.img")
    h = header(p)
    h[0x1FC] ^= 1
    put_header(p, h, crc=False)
    expect(t, p, 4, "the primary's CRC", "-n")

    # The alternate's CRC: an error with -n (and nothing written); -y rewrites it; then clean.
    p = fresh(t, base, "f.img")
    h = header(p, alt)
    h[0x1FC] ^= 1
    put_header(p, h, alt, crc=False)
    before = sha(p)
    expect(t, p, 4, "the alternate's CRC", "-n")
    expect(t, p, 4, "the alternate's CRC", )
    check(sha(p) == before, "-n and the default never write")
    expect(t, p, 1, "the alternate's CRC", "-y")
    expect(t, p, 0, "after repairing the alternate", "-n")

    # The alternate disagreeing on a shared field (a valid name), and on a counter that may lag (not an error).
    p = fresh(t, base, "f.img")
    h = header(p, alt)
    h[0xD1:0xD5] = b"Bash"
    put_header(p, h, alt)
    expect(t, p, 4, "the alternate's name differs", "-n")
    expect(t, p, 1, "the alternate's name differs", "-y")
    expect(t, p, 0, "after rewriting the alternate", "-n")
    p = fresh(t, base, "f.img")
    h = header(p, alt)
    struct.pack_into("<I", h, 0x14, 99)
    put_header(p, h, alt)
    expect(t, p, 0, "the alternate's next_id lags", "-n")

    # The free count: an error; -y sets it from the bitmap; then clean.
    p = fresh(t, base, "f.img")
    h = header(p)
    good = u32(h, 0x10)
    struct.pack_into("<I", h, 0x10, good - 5)
    put_header(p, h)
    expect(t, p, 4, "free_blocks wrong", "-n")
    expect(t, p, 1, "free_blocks wrong", "-y")
    check(u32(header(p), 0x10) == good, "-y set free_blocks from the bitmap")
    expect(t, p, 0, "after repairing free_blocks", "-n")

    # Bitmap bits: a reserved area's block freed, a free block marked, a bit past the end. An error named with
    # -n; from F3, -y sets each right (the volume otherwise sound), and it is clean after (point 35).
    h = header(base)
    bm = u32(h, 0x38) << h[6]
    cat = u32(h, 0x90)
    total = u32(h, 0x0C)
    for blk, what in [(cat, "a catalog block's bit clear"), (total - 10, "a free block's bit set"),
                      (total + 3, "a bit past the volume's end"), (0, "the boot area's bit clear"),
                      (total - 1, "the alternate's block bit clear")]:
        p = fresh(t, base, "f.img")
        byte = bytearray(read_at(p, bm + blk // 8, 1))
        byte[0] ^= 1 << (blk % 8)
        write_at(p, bm + blk // 8, bytes(byte))
        r = expect(t, p, 4, what, "-n")
        check("error:" in r.stdout and ("block" in r.stdout or "bits past" in r.stdout), f"{what}: named")
        r = expect(t, p, 1, what, "-y")
        check("fixed:" in r.stdout, f"{what}: repaired")
        expect(t, p, 0, f"after -y ({what})", "-n")

    # The flags: an error without -y; -y, finding the whole volume consistent, sets CLEAN, clears DAMAGED and
    # writes checked (point 24).
    for flags, what in [(0x0000, "CLEAN clear"), (0x0005, "DAMAGED set")]:
        p = fresh(t, base, "f.img")
        h = header(p)
        struct.pack_into("<H", h, 0x0A, flags)
        put_header(p, h)
        expect(t, p, 4, what, "-n")
        expect(t, p, 1, what, "-y")
        h = header(p)
        check(struct.unpack_from("<H", h, 0x0A)[0] == 1 and u32(h, 0x2C) != 0, f"{what}: -y left CLEAN and checked")
        check(header(p, alt)[0x0A] == 1, f"{what}: the alternate CLEAN too")
        expect(t, p, 0, f"after -y ({what})", "-n")
    # CLEAN clear and an error elsewhere: -y leaves CLEAN clear.
    p = fresh(t, base, "f.img")
    h = header(p)
    struct.pack_into("<H", h, 0x0A, 0)
    put_header(p, h)
    h = header(p)
    node0 = u32(h, 0x90) << h[6]
    write_at(p, node0 + 16 + 20, struct.pack("<I", 7))         # the catalog's free_nodes
    expect(t, p, 4, "CLEAN clear and free_nodes wrong", "-y")
    check(struct.unpack_from("<H", header(p), 0x0A)[0] == 0 and u32(header(p), 0x2C) == 0,
          "-y with errors left sets neither CLEAN nor checked")
    p = fresh(t, base, "f.img")
    h = header(p)
    struct.pack_into("<H", h, 0x0A, 0x0003)
    put_header(p, h)
    expect(t, p, 0, "LOCKED is no error", "-n")

    # A tree's header node.
    p = fresh(t, base, "f.img")
    h = header(p)
    node0 = u32(h, 0x90) << h[6]
    write_at(p, node0 + 16 + 24, struct.pack("<H", 2048))      # node_size
    expect(t, p, 4, "the catalog's header node's node_size", "-n")
    p = fresh(t, base, "f.img")
    node0 = u32(h, 0x4C) << h[6]
    write_at(p, node0 + 80, b"\x03")                           # a map bit past the tree's one node
    expect(t, p, 4, "the extents tree's map", "-n")

    # Nothing there at all; usage; a missing image.
    p = t.path("zero.img")
    with open(p, "wb") as f:
        f.truncate(1 << 20)
    expect(t, p, 4, "an image of zeros", "-n")
    r = t.fsck(base, "-n", "-y")
    check(r.returncode == 16, "-n with -y is a usage error")
    expect(t, t.path("missing.img"), 8, "a missing image")


def test_golden_v0(t):
    """Version 0's golden images, the draft's: each refused by fsck.oofs (8, naming both versions and saying what to
    do; nothing written, even with -y), and each, with its two headers' version set to 1 and their CRCs made good,
    the bytes of version 1's image: the layout didn't change. (oofs's refusal: tests/test_oofs.py.)"""
    for v1, name in GOLDEN_V0.items():
        p = t.path("v0-" + name[:-3])
        with gzip.open(os.path.join(ROOT, "tests", "golden", name), "rb") as src, open(p, "wb") as dst:
            shutil.copyfileobj(src, dst)
        before = sha(p)
        r = expect(t, p, 8, f"{name}: refused", "-n")
        check("version 0; this is version 1" in r.stdout and "the draft before the format froze" in r.stdout,
              f"{name}: the message names both, and says what to do")
        expect(t, p, 8, f"{name}: refused with -y", "-y")
        check(sha(p) == before, f"{name}: nothing written")
        for off in (HDR, alt_offset(p)):
            h = header(p, off)
            check(struct.unpack_from("<H", h, 4)[0] == 0, f"{name}: version 0 at {off}")
            struct.pack_into("<H", h, 4, 1)
            put_header(p, h, off)
        with gzip.open(v1, "rb") as f:
            check(hashlib.sha256(f.read()).hexdigest() == sha(p), f"{name}: version 1's bytes but the version")


def test_golden(t):
    """The committed version-1 image: fsck clean, and its bytes as the spec's "A new volume" says. mkfs.oofs
    makes the same bytes today: its root leaf comes from the node layer's insert and the catalog's record builders,
    so this pins them to the spec's new volume."""
    p = t.path("golden.img")
    with gzip.open(GOLDEN, "rb") as src, open(p, "wb") as dst:
        shutil.copyfileobj(src, dst)
    expect(t, p, 0, "the golden image", "-n")
    q = t.path("golden-again.img")
    r = t.mkfs(q, "-s", "1M", "-L", "Golden", "-T", "2026-12-03T12:00:00")
    check(r.returncode == 0 and sha(q) == sha(p), "mkfs.oofs makes the golden image's bytes again")
    h = header(p)
    check(bytes(h[0:4]) == b"OOFS" and struct.unpack_from("<H", h, 4)[0] == 1, "golden: magic, version 1")
    check(h[6] == 10 and h[7] == 12 and h[8] == 0 and h[9] == 0, "golden: shifts, encoding, copy")
    check(struct.unpack_from("<H", h, 0x0A)[0] == 1, "golden: CLEAN")
    check(u32(h, 0x0C) == 1024, "golden: total_blocks")
    check(u32(h, 0x14) == 16 and u32(h, 0x18) == 1 and u32(h, 0x1C) == 0 and u32(h, 0x20) == 0,
          "golden: next_id 16, change 1, no files or folders")
    date = (46 << 25) | (12 << 21) | (3 << 16) | (12 << 11)
    check(u32(h, 0x24) == date and u32(h, 0x28) == date and u32(h, 0x2C) == 0, "golden: dates")
    check(h[0xD0] == 6 and bytes(h[0xD1:0xD7]) == b"Golden", "golden: name")
    check(zlib.crc32(bytes(h[:0x1FC])) == u32(h, 0x1FC), "golden: CRC")
    a = header(p, alt_offset(p))
    check(a[9] == 1 and bytes(a[:9]) == bytes(h[:9]) and a[10:0x1FC] == h[10:0x1FC], "golden: the alternate")
    check(read_at(p, 0, 1024) == bytes(1024), "golden: the boot area zeroed")
    # the catalog: a header node, then a leaf with the root folder and its thread
    n = 1 << h[7]
    cat = read_at(p, u32(h, 0x90) << h[6], 2 * n)
    hn, leaf = cat[:n], cat[n:]
    check(hn[8] == 1 and hn[9] == 0 and struct.unpack_from("<H", hn, 10)[0] == 2, "golden: catalog header node")
    check(struct.unpack_from("<IIIIIIHHHB", hn, 16) == (1, 1, 1, 2, 2, 0, 4096, 260, 1, 1),
          "golden: catalog header record")
    check(struct.unpack_from("<HHH", hn, n - 6) == (n - 6, 80, 16), "golden: catalog header offsets")
    check(leaf[8] == 3 and leaf[9] == 1 and struct.unpack_from("<H", leaf, 10)[0] == 2, "golden: the leaf")
    check(struct.unpack_from("<HHH", leaf, n - 6) == (138, 122, 16), "golden: the leaf's offsets")
    root = leaf[16:122]
    check(root[:6] == bytes(6), "golden: the root's key")
    check(struct.unpack_from("<HHI", root, 6) == (1, 0, 1), "golden: the root's kind and id")
    check(struct.unpack_from("<III", root, 6 + 16) == (date, date, date), "golden: the root's dates")
    check(struct.unpack_from("<II", root, 6 + 72) == (0, 1), "golden: the root's entries and change")
    check(leaf[122:138] == bytes.fromhex("01000000000003000100000000000000"), "golden: the root's thread")
    ext = read_at(p, u32(h, 0x4C) << h[6], n)
    check(struct.unpack_from("<IIIIIIHHHB", ext, 16) == (0, 0, 0, 0, 1, 0, 4096, 10, 0, 2),
          "golden: extents tree header record")


# ---- the catalog, by the spec alone ----

def spec_table(name):
    with open(os.path.join(ROOT, "spec", name), "rb") as f:
        return f.read()


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


class Catalog:
    """A catalog read from an image by spec/format.md: its nodes through the header's extents, every leaf record
    from first_leaf along the next links, and the index heights checked on the way down from the root."""

    def __init__(self, path):
        self.h = h = header(path)
        self.B, self.N = 1 << h[6], 1 << h[7]
        data = b""
        for i in range(8):
            start, count = struct.unpack_from("<II", h, 0x90 + 8 * i)
            if count:
                data += read_at(path, start * self.B, count * self.B)
        self.data = data
        check(len(data) == u32(h, 0x8C), "catalog: its extents hold its length")
        hn = self.node(0)
        (self.root, self.first, self.last, self.nrecords, self.nodes, self.free, nsize, maxkey, self.depth,
         tree) = struct.unpack_from("<IIIIIIHHHB", hn, 16)
        check(nsize == self.N and maxkey == 260 and tree == 1, "catalog: header record")

    def node(self, k):
        return self.data[k * self.N:(k + 1) * self.N]

    def records(self, b):
        n = u16(b, 10)
        offs = [u16(b, self.N - 2 - 2 * i) for i in range(n + 1)]
        return [b[offs[i]:offs[i + 1]] for i in range(n)]

    def leaves(self):
        k, prev, out = self.first, 0, []
        while k:
            b = self.node(k)
            check(b[8] == 3 and b[9] == 1 and u32(b, 4) == prev, "catalog: leaf %d's kind, height, prev" % k)
            out += self.records(b)
            prev, k = k, u32(b, 0)
        check(prev == self.last, "catalog: last_leaf")
        return out

    def index_check(self):
        """Down from the root (one level of index here): each index record's key at most its child's least, which
        is below the next record's key; each child one height lower. (spec/format.md, "In an index node")"""
        level = [self.root]
        for height in range(self.depth, 0, -1):
            nxt = []
            for k in level:
                b = self.node(k)
                check(b[9] == height and b[8] == (3 if height == 1 else 2), "catalog: node %d's height" % k)
                if height > 1:
                    recs = self.records(b)
                    for i, r in enumerate(recs):
                        child = u32(r, len(r) - 4)
                        first = key_of(self.records(self.node(child))[0])[0]
                        check(key_of(r)[0] <= first, "catalog: index key <= child %d's least" % child)
                        if i + 1 < len(recs):
                            check(first < key_of(recs[i + 1])[0], "catalog: child %d's least < the next key" % child)
                        nxt.append(child)
            level = nxt


def key_of(r):
    n = r[4]
    return (u32(r, 0), bytes(r[5:5 + n])), (5 + n + 1) & ~1


def typed_name(places, cmap, order, fold):
    out = bytearray()
    for i, p in enumerate(places):
        c = next(c for c in range(256) if fold[c] == c and order[c] == p)
        if cmap[i // 8] >> (i % 8) & 1:
            c = next(u for u in range(256) if u != c and fold[u] == c)
        out.append(c)
    return bytes(out)


def test_golden_catalog(t):
    """The committed catalog image (made by tests/golden.c): fsck clean, the same bytes made again, and its catalog
    decoded by the spec alone: keys rising, every record's thread and every thread's record, each folder's entries,
    the volume's counts and next_id, the names as typed and each folder's listing in dictionary order."""
    p = t.path("golden-cat.img")
    with gzip.open(GOLDEN_CAT, "rb") as src, open(p, "wb") as dst:
        shutil.copyfileobj(src, dst)
    expect(t, p, 0, "the catalog golden image", "-n")
    q = t.path("golden-cat-again.img")
    r = subprocess.run([t.golden_bin, q], capture_output=True, text=True)
    check(r.returncode == 0 and sha(q) == sha(p), "tests/golden.c makes the catalog golden image's bytes again")
    order, fold = spec_table("order.bin"), spec_table("fold.bin")
    c = Catalog(p)
    check(c.depth == 2 and c.nodes > 2, "catalog golden: the tree grew and is two deep")
    c.index_check()
    recs = c.leaves()
    check(len(recs) == c.nrecords, "catalog golden: records")
    keys = [key_of(r)[0] for r in recs]
    check(all(keys[i] < keys[i + 1] for i in range(len(keys) - 1)), "catalog golden: keys rising")
    entries, threads = {}, {}
    for r in recs:
        (parent, places), K = key_of(r)
        kind = u16(r, K)
        if kind == 3:
            n = r[K + 8]
            threads[parent] = (u16(r, K + 2), u32(r, K + 4), bytes(r[K + 9:K + 9 + n]))
            check(len(r) == 6 + ((9 + n + 1) & ~1) and places == b"", "catalog golden: a thread's form")
        else:
            n = len(places)
            cmap = r[K + 100:]
            check(len(cmap) == ((n + 7) // 8 + 1) & ~1, "catalog golden: a case map's size")
            ident = u32(r, K + 4)
            entries[ident] = dict(kind=kind, parent=parent, places=places,
                                  name=typed_name(places, cmap, order, fold),
                                  count=u32(r, K + 72), change=u32(r, K + 76))
    check(sorted(threads) == sorted(entries), "catalog golden: a thread for each record, a record for each")
    for ident, e in entries.items():
        check(threads.get(ident) == (e["kind"], e["parent"], e["places"]), "catalog golden: thread %d" % ident)
        if e["kind"] == 1:
            check(e["count"] == sum(1 for f in entries.values() if f["parent"] == ident and f is not e),
                  "catalog golden: folder %d's entries" % ident)
    h = c.h
    files = sum(1 for e in entries.values() if e["kind"] == 2)
    folders = sum(1 for e in entries.values() if e["kind"] == 1) - 1
    check(u32(h, 0x1C) == files == 18 and u32(h, 0x20) == folders == 4, "catalog golden: file and folder counts")
    check(u32(h, 0x14) == 39 and max(entries) == 38, "catalog golden: next_id past every ID")
    listing = {}
    for ident, e in sorted(entries.items(), key=lambda x: (x[1]["parent"], x[1]["places"])):
        listing.setdefault(e["parent"], []).append(e["name"])
    check(listing.get(16) == [b"Apple", "Été".encode("latin-1"), b"Letter.txt", b"Old"],
          "catalog golden: Documents in dictionary order, names as typed")
    check(listing.get(17) == ["Straße".encode("latin-1"), b"Zebra Game"], "catalog golden: Games, as moved")
    check(listing.get(1) == [b"Documents", b"Games", b"Music", b"README"], "catalog golden: the root")
    check(24 in entries and entries[24]["count"] == 0 and 25 not in entries, "catalog golden: the removed file")


def test_golden_files(t):
    """The committed files image (tests/golden.c files): fsck clean, the same bytes made again, and decoded by the
    spec alone: each file's extents from its record and, past its 3, from the extents tree's overflow records in
    position order; its blocks exactly ceil(length / B); its bytes the pattern it was written with (zeros over a
    gap); the folder's attribute stream; and the bitmap exactly the blocks that something owns, none owned twice
    (spec/format.md, "Extents and streams", "The allocation bitmap", "The extents overflow tree")."""
    p = t.path("golden-files.img")
    with gzip.open(GOLDEN_FILES, "rb") as src, open(p, "wb") as dst:
        shutil.copyfileobj(src, dst)
    expect(t, p, 0, "the files golden image", "-n")
    q = t.path("golden-files-again.img")
    r = subprocess.run([t.golden_bin, "files", q], capture_output=True, text=True)
    check(r.returncode == 0 and sha(q) == sha(p), "tests/golden.c files makes the files golden image's bytes again")
    c = Catalog(p)
    h, B = c.h, c.B
    total = u32(h, 0x0C)
    image = open(p, "rb").read()

    # the extents tree: its nodes through the header's 8 extents, its leaves from first_leaf
    ext = b""
    for i in range(8):
        start, count = struct.unpack_from("<II", h, 0x4C + 8 * i)
        if count:
            ext += image[start * B:(start + count) * B]
    check(len(ext) == u32(h, 0x48), "files golden: the extents tree's extents hold its length")
    N = c.N
    hn = ext[0:N]
    root, first, last, nrec = struct.unpack_from("<IIII", hn, 16)
    check(hn[16 + 30] == 2 and struct.unpack_from("<H", hn, 16 + 26)[0] == 10, "files golden: extents header record")
    over, k = {}, first
    while k:
        b = ext[k * N:(k + 1) * N]
        check(b[8] == 3 and b[9] == 1, "files golden: an extents leaf")
        n = u16(b, 10)
        offs = [u16(b, N - 2 - 2 * i) for i in range(n + 1)]
        for i in range(n):
            rec = b[offs[i]:offs[i + 1]]
            check(len(rec) == 74 and rec[5] == 0, "files golden: an overflow record's length and reserved byte")
            ident, fork, pos = u32(rec, 0), rec[4], u32(rec, 6)
            exts = [struct.unpack_from("<II", rec, 10 + 8 * j) for j in range(8)]
            over.setdefault((ident, fork), []).append((pos, exts))
        k = u32(b, 0)
    check(sum(len(x) for x in over.values()) == nrec, "files golden: the extents tree's records")

    owned = [0] * total

    def own(start, count):
        for blk in range(start, start + count):
            check(0 <= blk < total, "files golden: a block inside the volume")
            if 0 <= blk < total:
                owned[blk] += 1

    def stream(ident, fork, slots, length):
        """The stream's extents, in order: the record's, then the overflow records', positions checked."""
        exts = [e for e in slots if e[1]]
        check(all(e == (0, 0) for e in slots[len(exts):]), "files golden: used slots first, unused zero")
        recs = sorted(over.get((ident, fork), []))
        pos = sum(e[1] for e in exts)
        check(not recs or len(exts) == len(slots), "files golden: overflow only past full slots")
        for i, (rpos, rexts) in enumerate(recs):
            check(rpos == pos, "files golden: an overflow record's position (ID %d)" % ident)
            used = [e for e in rexts if e[1]]
            check(used and (i == len(recs) - 1 or len(used) == 8), "files golden: only the last has unused slots")
            exts += used
            pos += sum(e[1] for e in used)
        check(pos == (length + B - 1) // B, "files golden: ID %d's blocks are ceil(length / B)" % ident)
        data = b"".join(image[s * B:(s + n) * B] for s, n in exts)[:length]
        for s, n in exts:
            own(s, n)
        return data, recs

    # the reserved areas and the trees
    own(0, 1 if h[6] >= 11 else (3 if h[6] == 9 else 2))
    own(total - 1, 1)
    own(u32(h, 0x38), u32(h, 0x3C))
    own(u32(h, 0x40), u32(h, 0x44))
    for base in (0x4C, 0x90):
        for i in range(8):
            start, count = struct.unpack_from("<II", h, base + 8 * i)
            own(start, count)

    def pattern(seed, length, holes=()):
        out = bytearray((7 * i + 13 * seed + i // 256) & 0xFF for i in range(length))
        for a, b in holes:
            out[a:b] = bytes(b - a)
        return bytes(out)

    want = {"empty": (1, 0), "one": (2, 1), "block": (3, 1024), "block+1": (4, 1025), "Odd.txt": (5, 5000),
            "Big.bin": (6, 102400), "Fragmented": (7, 12 * 1024), "Grown": (9, 3100), "Cut": (10, 2500)}
    seen = {}
    for rec in c.leaves():
        (parent, places), K = key_of(rec)
        kind = u16(rec, K)
        if kind not in (1, 2):
            continue
        d = rec[K:]
        ident = u32(d, 4)
        alen = u32(d, 28)
        adata, _ = stream(ident, 1, [struct.unpack_from("<II", d, 32)], alen)
        if kind == 1:
            if ident == 16:
                check(alen == 22 and adata == b"OOAT\0\0\1\0CMNT\5\0\0\0hello\0",
                      "files golden: Docs's attribute stream, one comment item")
            else:
                check(alen == 0, "files golden: no attribute stream")
            continue
        name = typed_name(places, rec[K + 100:], spec_table("order.bin"), spec_table("fold.bin")).decode("latin-1")
        length = u32(d, 72)
        data, recs = stream(ident, 0, [struct.unpack_from("<II", d, 76 + 8 * i) for i in range(3)], length)
        seen[name] = (length, data, recs)
    check(sorted(seen) == sorted(want), "files golden: the files")
    for name, (seed, length) in want.items():
        got = seen.get(name, (None, None, None))
        holes = [(100, 3000)] if name == "Grown" else []
        check(got[0] == length and got[1] == pattern(seed, length, holes), "files golden: %s's length and bytes" % name)
    recs = seen.get("Fragmented", (0, 0, []))[2]
    check([r[0] for r in recs] == [3, 11] and nrec == 2, "files golden: Fragmented's two overflow records, at 3 and 11")

    # the bitmap: exactly what is owned, nothing twice; free_blocks its 0s
    bm = image[u32(h, 0x38) * B:(u32(h, 0x38) + u32(h, 0x3C)) * B]
    bits = [bm[i // 8] >> (i % 8) & 1 for i in range(total)]
    check(max(owned) == 1, "files golden: no block owned twice")
    check(bits == [1 if o else 0 for o in owned], "files golden: the bitmap is exactly what is owned")
    check(u32(h, 0x10) == bits.count(0), "files golden: free_blocks")
    check(any(owned[i] == 0 and any(owned[i - j] for j in range(1, 3)) for i in range(3, total - 3)),
          "files golden: the removed file's blocks are free between Fragmented's")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True, help="the build directory holding mkfs.oofs and fsck.oofs")
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="oofs-test-") as tmp:
        t = Tools(os.path.abspath(args.bin), tmp)
        test_sizes(t)
        test_mkfs_refuses(t)
        test_damage(t)
        test_golden(t)
        test_golden_v0(t)
        test_golden_catalog(t)
        test_golden_files(t)
    print(f"test_tools ({args.bin}): {count} checks, {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
