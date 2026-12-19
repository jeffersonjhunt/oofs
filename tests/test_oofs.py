#!/usr/bin/env python3
"""oofs, the command set (F7), end to end on image files: ls, info, cp both ways and within, mkdir, rm, settype,
flags, pack and unpack, and the bundle check, with their exit codes and refusals; fsck.oofs clean after each.

OO-Single files are also written here from spec/single.md alone, by a writer of this test's own (not the C), so
that the spec and the code are held to each other: such a file, with every kind of metadata, unpacks to what it
says, and packs again to the same bytes.

    python3 -I tests/test_oofs.py --bin build/rel

Standard library only. Images go in a temporary directory (TMPDIR).
"""

import argparse
import filecmp
import gzip
import os
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

failures = []
count = 0


def check(cond, what):
    global count
    count += 1
    if not cond:
        failures.append(what)
        print("FAIL:", what)


# ---- an OO-Single writer from the spec ----

def _crc32c_table():
    t = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
        t.append(c)
    return t


CRC32C = _crc32c_table()


def crc32c(b, crc=0):
    crc ^= 0xFFFFFFFF
    for x in b:
        crc = CRC32C[(crc ^ x) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


def date(y, mo, d, h, mi, s):
    return (y - 1980) << 25 | mo << 21 | d << 16 | h << 11 | mi << 5 | s // 2


def attr_stream(items):
    if not items:
        return b""
    out = b"OOAT" + struct.pack("<HH", 0, len(items))
    for tag, val in sorted(items):
        out += tag + struct.pack("<I", len(val)) + val + (b"\0" if len(val) & 1 else b"")
    return out


def osg(name, data=b"", kind=2, flags=0, type_=b"\0" * 4, creator=b"\0" * 4, created=0, modified=0,
        finder=b"\0" * 32, items=(), inner=False, version=0):
    """One entry: its data (a file's bytes, or a folder's entries), its metadata, its footer."""
    n = name.encode("utf-8")
    a = attr_stream(list(items))
    meta = struct.pack("<HH4s4sII32sHHI", kind, flags, type_, creator, created, modified, finder, len(n), 0, len(a))
    meta += n + (b"\0" if len(n) & 1 else b"") + a
    foot = b"OOSG" + struct.pack("<HHIIIII", version, 1 if inner else 0, len(data), len(meta), crc32c(data),
                                 crc32c(meta), 0)
    foot += struct.pack("<I", crc32c(foot))
    return data + meta + foot


# ---- the tools ----

class Tools:
    def __init__(self, bindir, tmp):
        self.bin = bindir
        self.tmp = tmp

    def run(self, *args, inp=None, env=None):
        return subprocess.run([os.path.join(self.bin, args[0]), *args[1:]], capture_output=True, text=True,
                              input=inp, env=env)

    def oofs(self, img, *args):
        return self.run("oofs", img, *args)

    def ok(self, img, *args):
        r = self.oofs(img, *args)
        check(r.returncode == 0, "oofs %s: exit %d (%s)" % (" ".join(args), r.returncode, r.stderr.strip()))
        return r.stdout

    def mkfs(self, name, size="16M"):
        p = self.path(name)
        if os.path.exists(p):
            os.unlink(p)
        r = self.run("mkfs.oofs", "-q", "-s", size, "-L", "Test", p)
        if r.returncode:
            raise SystemExit("mkfs.oofs failed: " + r.stderr)
        return p

    def clean(self, img, what):
        r = self.run("fsck.oofs", img)
        check(r.returncode == 0, "fsck.oofs clean after %s (%s)" % (what, r.stdout.strip()))

    def path(self, name):
        return os.path.join(self.tmp, name)


def info(t, img, path):
    """oofs info -x as a dict; items as a list of (tag, length, hex)."""
    out = t.ok(img, "info", "-x", path)
    d, items = {}, []
    for line in out.splitlines():
        if line.startswith("item "):
            q = line.index("'")
            tag = line[q + 1:q + 5]
            items.append([tag, int(line[q + 7:].strip()), ""])
        elif line.startswith("          ") and items:
            items[-1][2] = line.strip()
        else:
            k, _, v = line.partition(" ")
            d[k] = v.strip()
    d["items"] = items
    return d


def kept(d):
    """What a copy keeps: all but the ID, the access date and a folder's counter."""
    return {k: v for k, v in d.items() if k not in ("id", "accessed", "change")}


# ---- the tests ----

def test_usage(t):
    img = t.mkfs("u.oofs")
    for args in ([], [img], [img, "nosuch"], [img, "ls", "a", "b"], [img, "settype", "x"], [img, "cp", "a"]):
        r = t.run("oofs", *args)
        check(r.returncode == 2 and "usage: oofs" in r.stderr, "usage: oofs %s exits 2" % " ".join(args[1:]))
    r = t.oofs(t.path("missing.oofs"), "ls")
    check(r.returncode == 1 and "missing.oofs" in r.stderr, "a missing image: exit 1, named")
    r = t.oofs(img, "ls", "/nosuch")
    check(r.returncode == 1 and "nosuch: no such" in r.stderr.lower(), "ls of nothing: exit 1 (%s)" % r.stderr)
    # version 0's golden image, the draft's: refused, read or written, naming both versions
    v0 = t.path("v0.oofs")
    with gzip.open(os.path.join(ROOT, "tests", "golden", "v0-1m.oofs.gz"), "rb") as src, open(v0, "wb") as dst:
        dst.write(src.read())
    for args in (["ls"], ["mkdir", "/x"]):
        r = t.oofs(v0, *args)
        check(r.returncode == 1 and "format version 0; this reads version 1 only" in r.stderr
              and "the draft before the format froze" in r.stderr, "version 0 refused: %s (%s)" % (args[0], r.stderr))


def test_files(t):
    img = t.mkfs("f.oofs")
    src = t.path("hello.txt")
    with open(src, "wb") as f:
        f.write(b"hello, OOFS\n")
    big = t.path("big.bin")
    with open(big, "wb") as f:
        f.write(os.urandom(300000))
    t.ok(img, "mkdir", ":/Docs")
    t.ok(img, "mkdir", "-p", "/Docs/a/b/c")
    t.ok(img, "cp", src, ":/Docs/")
    t.ok(img, "cp", big, ":/Docs/a/data.bin")
    ls = " ".join(t.ok(img, "ls", "-l", "/Docs").split())      # the fields, not the columns' padding
    check("TEXT - ------ 12 " in ls and "hello.txt" in ls, "ls -l: a .txt arrives as TEXT (%s)" % ls)
    check(t.ok(img, "ls", "/Docs").split() == ["a/", "hello.txt"], "ls: the names in order, folders marked")
    check("BINA" in t.ok(img, "ls", "-l", "/Docs/a/data.bin"), "a .bin arrives as BINA")
    d = info(t, img, "/Docs/hello.txt")
    check(d["kind"] == "file" and d["type"] == "'TEXT'" and d["creator"] == "none" and d["length"] == "12",
          "info: kind, type, creator, length (%s)" % d)
    # out again, byte for byte
    out = t.path("out.bin")
    t.ok(img, "cp", ":/Docs/a/data.bin", out)
    check(filecmp.cmp(big, out, shallow=False), "cp out: the same bytes")
    r = t.oofs(img, "cp", ":/Docs/a/data.bin", out)
    check(r.returncode == 1 and "cp -f" in r.stderr, "cp out over a host file: refused without -f")
    t.ok(img, "cp", "-f", ":/Docs/hello.txt", out)
    check(open(out, "rb").read() == b"hello, OOFS\n", "cp -f out: replaced")
    r = t.oofs(img, "cp", src, ":/Docs/hello.txt")
    check(r.returncode == 1 and "cp -f" in r.stderr, "cp in over a file: refused without -f")
    t.ok(img, "cp", "-f", big, ":/Docs/hello.txt")
    check("300000" in t.ok(img, "ls", "-l", "/Docs/hello.txt"), "cp -f in: replaced")
    r = t.oofs(img, "cp", src, big)
    check(r.returncode == 1, "cp with no volume path: refused")
    # folders both ways
    tree = t.path("tree")
    os.makedirs(os.path.join(tree, "sub", "deeper"), exist_ok=True)
    for i, p in enumerate(["a.txt", "sub/b.c", "sub/deeper/c.816", "Résumé.txt"]):
        with open(os.path.join(tree, p), "wb") as f:
            f.write(os.urandom(1000 * i + 1))
    r = t.oofs(img, "cp", tree, ":/T")
    check(r.returncode == 1 and "cp -r" in r.stderr, "cp of a folder without -r: refused")
    t.ok(img, "cp", "-r", tree, ":/T")
    check("X816" in t.ok(img, "ls", "-l", "/T/sub/deeper"), "cp -r: a .816 arrives as X816")
    back = t.path("back")
    t.ok(img, "cp", "-r", ":/T", back)
    cmp = filecmp.dircmp(tree, back)
    check(not cmp.diff_files and not cmp.left_only and not cmp.right_only
          and filecmp.cmp(os.path.join(tree, "sub/deeper/c.816"), os.path.join(back, "sub/deeper/c.816"), False)
          and os.path.exists(os.path.join(back, "Résumé.txt")),
          "cp -r in and out: the same tree, names in UTF-8")
    t.clean(img, "copies")
    # within the volume, with its metadata
    t.ok(img, "settype", "/Docs/a/data.bin", "PNGf", "OODS")
    t.ok(img, "flags", "/Docs/a/data.bin", "+hidden", "+archived")
    t.ok(img, "cp", ":/Docs/a/data.bin", ":/copy.bin")
    check(kept(info(t, img, "/copy.bin")) == {**kept(info(t, img, "/Docs/a/data.bin")), "name": "copy.bin"},
          "cp within: every field kept")
    t.ok(img, "cp", "-r", ":/T", ":/Docs")
    check(t.ok(img, "ls", "/Docs/T/sub/deeper") == "c.816\n", "cp -r within: into a folder, under its name")
    r = t.oofs(img, "cp", "-r", ":/Docs", ":/Docs/a")
    check(r.returncode == 1 and "into itself" in r.stderr, "cp -r of a folder into itself: refused")
    # settype, flags, and LOCKED
    r = t.oofs(img, "settype", "/copy.bin", "ZZZZ")
    check(r.returncode == 0 and "not registered" in r.stderr, "settype ZZZZ: set, with a warning")
    r = t.oofs(img, "settype", "/copy.bin", "mydb", "none")
    check(r.returncode == 0 and r.stderr == "", "settype of a private code: no warning")
    check("mydb -" in t.ok(img, "ls", "-l", "/copy.bin"), "settype: type and creator set")
    r = t.oofs(img, "settype", "/copy.bin", "TOOLONG")
    check(r.returncode == 1, "settype of five characters: refused")
    t.ok(img, "flags", "/copy.bin", "+locked")
    check(t.ok(img, "flags", "/copy.bin").strip() == "locked,hidden,archived", "flags: shown as words")
    for args in (("rm", "/copy.bin"), ("settype", "/copy.bin", "TEXT"), ("cp", "-f", src, ":/copy.bin")):
        r = t.oofs(img, *args)
        check(r.returncode == 1 and "locked" in r.stderr, "%s of a LOCKED file: refused" % args[0])
    r = t.oofs(img, "flags", "/copy.bin", "+customicon")
    check(r.returncode == 1 and "ICON" in r.stderr, "flags +customicon with no ICON item: refused")
    r = t.oofs(img, "flags", "/copy.bin", "+bundle")
    check(r.returncode == 1, "flags +bundle on a file: refused")
    r = t.oofs(img, "flags", "/copy.bin", "+nosuch")
    check(r.returncode == 1 and "not a flag" in r.stderr, "flags +nosuch: refused")
    t.ok(img, "rm", "-f", "/copy.bin")
    r = t.oofs(img, "rm", "/Docs")
    check(r.returncode == 1 and "rm -r" in r.stderr, "rm of a folder with entries: refused")
    t.ok(img, "rm", "-r", "/Docs")
    r = t.oofs(img, "rm", "/")
    check(r.returncode == 1, "rm of the root: refused")
    check(t.ok(img, "ls", "/").split() == ["T/"], "rm -r: gone")
    r = t.oofs(img, "mkdir", "/T")
    check(r.returncode == 1 and "name is taken" in r.stderr, "mkdir of a name there: refused")
    r = t.oofs(img, "mkdir", "/bad:name")
    check(r.returncode == 1 and "not a name" in r.stderr, "mkdir of a name with ':': refused")
    t.clean(img, "metadata, rm")


def test_single_from_spec(t):
    """An OO-Single file written from the spec, with every kind of metadata, unpacked; info agrees; packed again,
    the same bytes; and a folder of them, a bundle, the same."""
    img = t.mkfs("s.oofs")
    body = os.urandom(70001)
    icon = bytes(range(256)) * 4
    big = os.urandom(65536)
    finder = bytes(range(1, 33))
    created, modified, backup = date(2001, 2, 3, 4, 5, 6), date(2026, 12, 3, 10, 0, 0), date(2026, 12, 1, 12, 0, 0)
    items = [(b"CMNT", b"read me first"), (b"ICON", icon), (b"BKUP", struct.pack("<I", backup)), (b"app1", b""),
             (b"zz z", big), (b"PREV", b"odd")]
    fileb = osg("Résumé.txt", body, flags=0x0001 | 0x0002 | 0x0004 | 0x0010 | 0x0020, type_=b"TEXT",
                creator=b"mydb", created=created, modified=modified, finder=finder, items=items)
    src = t.path("rich.oos")
    with open(src, "wb") as f:
        f.write(fileb)
    t.ok(img, "unpack", src, "/")
    d = info(t, img, "/Résumé.txt")
    want = {"name": "Résumé.txt", "kind": "file", "type": "'TEXT'", "creator": "'mydb'",
            "flags": "locked,hidden,system,customicon,archived", "created": "2001-02-03 04:05:06",
            "modified": "2026-12-03 10:00:00", "backup": "2026-12-01 12:00:00", "finder": finder.hex(),
            "length": "70001"}
    check(all(d.get(k) == v for k, v in want.items()), "unpack: every field as the file says (%s)"
          % {k: d.get(k) for k in want})
    check([(i[0], i[1], i[2]) for i in d["items"]] == [(tg.decode(), len(v), v.hex()) for tg, v in sorted(items)],
          "unpack: every item, in order, its bytes")
    out = t.path("rich2.oos")
    t.ok(img, "pack", "/Résumé.txt", out)
    check(open(out, "rb").read() == fileb, "packed again: the same bytes as the spec's writer made")
    check(open(out, "rb").read()[:len(body)] == body, "the data first: the front of the file is its data")
    r = t.oofs(img, "pack", "/Résumé.txt", out)
    check(r.returncode == 1 and "pack -f" in r.stderr, "pack over a host file: refused without -f")
    t.clean(img, "unpack from the spec")

    # a folder: a bundle and a file, the entries' own footers marked inner
    info_text = (b"NAME = Docs\nCREATOR = OODS\nCOMMAND = DOCS\nDOCTYPE = TEXT ext=TXT role=editor\n")
    ents = osg("DOCS.816", b"\xea\x60", type_=b"X816", created=created, modified=modified, inner=True) \
        + osg("INFO", info_text, type_=b"TEXT", created=created, modified=modified, inner=True)
    app = osg("Docs.app", ents, kind=1, flags=0x0008, type_=b"APPL", creator=b"OODS", created=created,
              modified=modified, items=[(b"CMNT", b"a bundle")], inner=True)
    top = osg("Apps", app + osg("note", b"n", created=created, modified=modified, inner=True), kind=1,
              created=created, modified=modified)
    srcf = t.path("apps.oos")
    with open(srcf, "wb") as f:
        f.write(top)
    t.ok(img, "mkdir", "/In")
    t.ok(img, "unpack", srcf, "/In")
    check(t.ok(img, "ls", "/In/Apps").split() == ["Docs.app/", "note"], "a folder unpacked: its entries")
    check("BUNDLE" not in t.ok(img, "ls", "-l", "/In/Apps") and "APPL OODS ---B--" in t.ok(img, "ls", "-l", "/In/Apps"),
          "the bundle flag restored")
    r = t.oofs(img, "bundle", "/In/Apps/Docs.app")
    check(r.returncode == 0 and "a sound bundle" in r.stdout, "the unpacked bundle checks sound (%s)" % r.stdout)
    t.ok(img, "pack", "/In/Apps", out + "2")
    check(open(out + "2", "rb").read() == top, "the folder packed again: the same bytes")
    r = t.oofs(img, "unpack", srcf, "/In")
    check(r.returncode == 1 and "there already" in r.stderr, "unpack over a name there: refused")
    t.ok(img, "unpack", srcf, "/In/Copy")
    check(t.ok(img, "ls", "/In/Copy").split() == ["Docs.app/", "note"], "unpack as another name")
    t.clean(img, "a folder from the spec")

    # refusals: nothing written, the volume clean
    before = t.ok(img, "ls", "-l", "/In")
    bad = {"cut.oos": top[:-1], "short.oos": top[:len(app)], "junk.oos": b"not an OO-Single file at all, " * 3,
           "v1.oos": osg("v1", b"x", version=1), "flip.oos": top[:100] + bytes([top[100] ^ 1]) + top[101:],
           "dots.oos": osg("..", b"x"), "slash.oos": osg("a/b", b"x"), "empty.oos": b""}
    wants = {"cut.oos": "or one cut short", "short.oos": "cut short", "junk.oos": "not an OO-Single file, or one cut short",
             "v1.oos": "version 1", "flip.oos": "fails its CRC", "dots.oos": "a name no volume can hold",
             "slash.oos": "a name no volume can hold", "empty.oos": "too short"}
    for name, b in bad.items():
        p = t.path(name)
        with open(p, "wb") as f:
            f.write(b)
        r = t.oofs(img, "unpack", p, "/In")
        check(r.returncode == 1 and wants[name] in r.stderr, "unpack %s: refused, saying %r (%s)"
              % (name, wants[name], r.stderr.strip()))
    check(t.ok(img, "ls", "-l", "/In") == before, "refused unpacks changed nothing")
    t.clean(img, "refused unpacks")

    # onto a fresh volume: packed by the tool, unpacked, every field the same
    img2 = t.mkfs("s2.oofs")
    t.ok(img, "pack", "/", t.path("all.oos"))
    t.ok(img2, "unpack", t.path("all.oos"), "/")
    for p in ("/Test/Résumé.txt", "/Test/In/Apps/Docs.app", "/Test/In/Apps/Docs.app/INFO"):
        a, b = kept(info(t, img, p[5:] or "/")), kept(info(t, img2, p))
        check(a == b, "a volume packed whole and unpacked: %s the same" % p)
    t.clean(img2, "a whole volume unpacked")


def test_bundle(t):
    img = t.mkfs("b.oofs")
    d = t.path("Viewer.app")
    os.makedirs(os.path.join(d, "RES"), exist_ok=True)
    with open(os.path.join(d, "INFO"), "w") as f:
        f.write("NAME = Viewer\nCREATOR = OODS\nVERSION = 1.0\nCOMMAND = VIEW\n"
                "DOCTYPE = TEXT ext=TXT icon=0 role=viewer\nOPENWITH = class:IMAG\n")
    for p, b in (("VIEW.816", b"\x60"), ("ICONS", b"i")):
        with open(os.path.join(d, p), "wb") as f:
            f.write(b)
    t.ok(img, "cp", "-r", d, ":/")
    r = t.oofs(img, "bundle", "/Viewer.app")
    check(r.returncode == 4 and "BUNDLE flag isn't set" in r.stdout and "no type" in r.stdout,
          "bundle: a plain folder has problems, exit 4 (%s)" % r.stdout)
    r = t.oofs(img, "bundle", "-m", "/Viewer.app")
    check(r.returncode == 0 and "a sound bundle" in r.stdout, "bundle -m: made one, and sound (%s)" % r.stdout)
    check("APPL OODS ---B--" in t.ok(img, "ls", "-l", "/"), "bundle -m: BUNDLE, APPL and INFO's creator")
    with open(os.path.join(d, "INFO"), "w") as f:
        f.write("NAME = Viewer\nCREATOR = OODS\nCOMMAND = VIEW\nOPENWITH = class:FOOB\nDOCTYPE = TEXT icon=1\n"
                "NEWKEY = later\n")
    t.ok(img, "cp", "-f", os.path.join(d, "INFO"), ":/Viewer.app/INFO")
    t.ok(img, "rm", "/Viewer.app/VIEW.816")
    r = t.oofs(img, "bundle", "/Viewer.app")
    out = r.stdout
    check(r.returncode == 4, "bundle: problems, exit 4")
    for want in ("INFO line 3: problem: COMMAND VIEW: no executable VIEW.816",
                 "INFO line 4: problem: OPENWITH: class 'FOOB' not registered",
                 "INFO line 5: problem: DOCTYPE needs one role", "INFO line 6: note: NEWKEY isn't a key",
                 "Viewer.app: 3 problems"):
        check(want in out, "bundle reports %r (%s)" % (want, out))
    r = t.oofs(img, "bundle", "-m", "/Viewer.app/INFO")
    check(r.returncode == 1 and "not a folder" in r.stderr, "bundle -m of a file: refused")
    t.ok(img, "mkdir", "/Plain")
    r = t.oofs(img, "bundle", "-m", "/Plain")
    check(r.returncode == 1 and "CREATOR" in r.stderr, "bundle -m with no INFO: refused, nothing changed")
    check("- - ------" in " ".join(t.ok(img, "ls", "-l", "/Plain/..").split()),
          "bundle -m refused: the folder as it was")
    r = t.oofs(img, "bundle", "-m", "-t", "mydc", "/Plain")
    check(r.returncode == 0, "bundle -m -t: a document bundle needs no INFO (%s)" % r.stdout)
    t.clean(img, "bundles")


def test_source_date_epoch(t):
    """SOURCE_DATE_EPOCH fixes the clock: the same copy made twice, seconds apart, gives the same bytes."""
    env = dict(os.environ, SOURCE_DATE_EPOCH="1796385600")    # 2026-12-04 12:00:00 UTC
    src = t.path("same.txt")
    with open(src, "wb") as f:
        f.write(b"the same file\n")
    images = []
    for n in range(2):
        if n:
            time.sleep(3)                   # past the volume's two-second step
        p = t.path("sde%d.oofs" % n)
        r = t.run("mkfs.oofs", "-q", "-s", "1M", "-L", "Test", p, env=env)
        check(r.returncode == 0, "mkfs.oofs with SOURCE_DATE_EPOCH (%s)" % r.stderr.strip())
        r = t.run("oofs", p, "cp", src, ":/same.txt", env=env)
        check(r.returncode == 0, "oofs cp with SOURCE_DATE_EPOCH (%s)" % r.stderr.strip())
        with open(p, "rb") as f:
            images.append(f.read())
    check(images[0] == images[1], "SOURCE_DATE_EPOCH: two volumes made seconds apart are byte-identical")
    r = t.run("oofs", p, "ls", env=dict(env, SOURCE_DATE_EPOCH="12x"))
    check(r.returncode == 2 and "SOURCE_DATE_EPOCH" in r.stderr, "a bad SOURCE_DATE_EPOCH: an error, named")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True, help="the build directory holding oofs, mkfs.oofs and fsck.oofs")
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="oofs-test-") as tmp:
        t = Tools(os.path.abspath(args.bin), tmp)
        test_usage(t)
        test_files(t)
        test_single_from_spec(t)
        test_bundle(t)
        test_source_date_epoch(t)
    print(f"test_oofs ({args.bin}): {count} checks, {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
