#!/usr/bin/env python3
"""oofs-fuse's smoke test, through the kernel: make a volume, mount it, write and read files and folders with
ordinary system calls, check what the design maps (inodes, modes, dates, names, and F5's extended attributes and
types by extension) and what a volume refuses, unmount, and fsck.oofs clean. Also: read-only and noatime mounts,
the image's lock, a file unlinked while open, and the daemon killed at a few points (F6: nothing that returned is
lost, and fsck.oofs clean after the next mount).

    python3 -I tests/test_fuse.py --bin build/rel

Needs /dev/fuse and libfuse 3's fusermount3: tools/fuse-check.sh runs it in a container. Standard library only.
"""

import argparse
import ctypes
import errno
import os
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time

failures = []
count = 0


def check(cond, what):
    global count
    count += 1
    if not cond:
        failures.append(what)
        print("FAIL:", what, flush=True)


def errno_of(fn, *args):
    """The errno fn(*args) fails with, or 0."""
    try:
        fn(*args)
    except OSError as e:
        return e.errno
    return 0


class Vol:
    def __init__(self, bindir, tmp, name, size="64M", mkfs_args=()):
        self.bin = bindir
        self.img = os.path.join(tmp, name + ".oofs")
        self.mnt = os.path.join(tmp, name + ".mnt")
        os.makedirs(self.mnt, exist_ok=True)
        if os.path.exists(self.img):
            os.unlink(self.img)
        r = subprocess.run([os.path.join(bindir, "mkfs.oofs"), "-q", "-s", size, *mkfs_args, self.img],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit("mkfs.oofs: " + r.stderr)
        self.mounted = False

    def mount(self, *opts, expect=0):
        args = [os.path.join(self.bin, "oofs-fuse")]
        if opts:
            args += ["-o", ",".join(opts)]
        r = subprocess.run(args + [self.img, self.mnt], capture_output=True, text=True)
        if expect == 0 and r.returncode:
            sys.exit("oofs-fuse: " + r.stderr)
        if r.returncode == 0:
            self.mounted = True
        return r

    def unmount(self):
        subprocess.run(["fusermount3", "-u", self.mnt], check=True)
        self.mounted = False
        self.wait_free()

    def wait_free(self):
        """The daemon writes CLEAN and closes the image after the kernel lets go: wait for its lock."""
        r = subprocess.run(["flock", "-w", "60", self.img, "true"])
        if r.returncode:
            sys.exit("the image is still locked a minute after unmounting")

    def fsck(self):
        return subprocess.run([os.path.join(self.bin, "fsck.oofs"), self.img], capture_output=True, text=True)

    def p(self, *parts):
        return os.path.join(self.mnt, *parts)


def write(path, data, mode="wb"):
    with open(path, mode) as f:
        f.write(data)


def read(path):
    with open(path, "rb") as f:
        return f.read()


def fsync(path):
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def renameat2(old, new, flags):
    libc = ctypes.CDLL(None, use_errno=True)
    AT_FDCWD = -100
    r = libc.renameat2(AT_FDCWD, old.encode(), AT_FDCWD, new.encode(), flags)
    return ctypes.get_errno() if r else 0


def xerr(fn, path, *args):
    """The errno an os.*xattr call fails with, or 0."""
    try:
        fn(path, *args)
    except OSError as e:
        return e.errno
    return 0


def xget(path, name):
    try:
        return os.getxattr(path, name)
    except OSError as e:
        return e.errno


def getxattr_sized(path, name, size):
    """getxattr(2) with a buffer of size bytes: (its result, errno)."""
    libc = ctypes.CDLL(None, use_errno=True)
    libc.getxattr.restype = ctypes.c_ssize_t
    buf = ctypes.create_string_buffer(max(size, 1))
    r = libc.getxattr(path.encode(), name.encode(), buf if size else None, ctypes.c_size_t(size))
    return r, ctypes.get_errno() if r < 0 else 0


# ---- the tests ----

def test_files(v):
    """Files and folders, written and read back through the kernel."""
    blobs = {}
    sizes = [0, 1, 511, 512, 513, 4095, 4096, 4097, 100000, 3 * 1024 * 1024 + 17]
    os.mkdir(v.p("docs"))
    os.makedirs(v.p("a", "b", "c"))
    for i, n in enumerate(sizes):
        data = os.urandom(n)
        name = v.p("docs" if i % 2 else "a/b/c", "f%d.bin" % n)
        write(name, data)
        blobs[name] = data
    for name, data in blobs.items():
        check(read(name) == data, "file %s reads back" % os.path.basename(name))
        check(os.stat(name).st_size == len(data), "file %s has its size" % os.path.basename(name))

    # appending, overwriting in the middle, writing past the end (no holes: the gap reads as zeros)
    p = v.p("docs", "grow")
    write(p, b"abc")
    write(p, b"def", "ab")
    with open(p, "r+b") as f:
        f.seek(1)
        f.write(b"XY")
        f.seek(10000)
        f.write(b"end")
    got = read(p)
    check(got[:6] == b"aXYdef" and got[6:10000] == bytes(9994) and got[10000:] == b"end", "append, overwrite, gap")

    # truncate down and up
    os.truncate(p, 4)
    check(read(p) == b"aXYd", "truncate down")
    os.truncate(p, 9000)
    check(read(p) == b"aXYd" + bytes(8996), "truncate up reads zeros")
    with open(p, "r+b") as f:
        f.truncate(0)
    check(os.stat(p).st_size == 0, "ftruncate to 0")

    # readdir: '.', '..' and the catalog's order (dictionary order, case kept)
    d = v.p("order")
    os.mkdir(d)
    names = ["zebra", "École", "apple", "Banana", "file10", "file2", "été"]
    for n in names:
        write(os.path.join(d, n), b"x")
    listed = os.listdir(d)
    check(listed == ["apple", "Banana", "École", "été", "file10", "file2", "zebra"],
          "readdir in OOFS order: %r" % listed)
    r = subprocess.run(["ls", "-a", d], capture_output=True, text=True)
    check(r.stdout.split("\n")[:2] == [".", ".."], "readdir gives . and ..")
    # a large folder, read in several replies, and removed while it is being read
    big = v.p("big")
    os.mkdir(big)
    for i in range(600):
        write(os.path.join(big, "entry-%04d-with-a-longish-name" % i), b"")
    check(len(os.listdir(big)) == 600, "600 entries listed")
    with os.scandir(big) as it:
        seen = 0
        for e in it:
            os.unlink(e.path)
            seen += 1
    check(seen == 600 and os.listdir(big) == [], "a folder emptied while it is read (rm -r's way)")
    os.rmdir(big)

    # rename and move, case changes, replacing
    os.rename(v.p("docs", "f1.bin"), v.p("a", "moved.bin"))
    check(read(v.p("a", "moved.bin")) == blobs[v.p("docs", "f1.bin")], "a file moved keeps its bytes")
    write(v.p("a", "keep"), b"old")
    write(v.p("a", "new"), b"new")
    ino = os.stat(v.p("a", "new")).st_ino
    os.rename(v.p("a", "new"), v.p("a", "keep"))
    check(read(v.p("a", "keep")) == b"new" and os.stat(v.p("a", "keep")).st_ino == ino,
          "a rename over a file replaces it")
    # a change of case alone never reaches the driver: the kernel finds both names are one inode and does
    # nothing (as on vfat); through another name it works (README.md, "Mounting on Linux")
    os.rename(v.p("a", "keep"), v.p("a", "KEEP"))
    check("keep" in os.listdir(v.p("a")), "a change of case alone is the kernel's no-op")
    os.rename(v.p("a", "keep"), v.p("a", "keep.tmp"))
    os.rename(v.p("a", "keep.tmp"), v.p("a", "KEEP"))
    check("KEEP" in os.listdir(v.p("a")) and "keep" not in os.listdir(v.p("a")), "a change of case by two renames")
    os.mkdir(v.p("emptydir"))
    os.mkdir(v.p("srcdir"))
    write(v.p("srcdir", "inner"), b"i")
    os.rename(v.p("srcdir"), v.p("emptydir"))
    check(read(v.p("emptydir", "inner")) == b"i", "a folder renamed over an empty folder")
    os.mkdir(v.p("full"))
    write(v.p("full", "x"), b"")
    os.mkdir(v.p("other"))
    check(errno_of(os.rename, v.p("other"), v.p("full")) == errno.ENOTEMPTY, "over a folder with entries: ENOTEMPTY")
    check(errno_of(os.rename, v.p("other"), v.p("full", "x")) == errno.ENOTDIR, "a folder over a file: ENOTDIR")
    check(errno_of(os.rename, v.p("full", "x"), v.p("other")) == errno.EISDIR, "a file over a folder: EISDIR")
    check(errno_of(os.rename, v.p("a"), v.p("a", "b", "inside")) == errno.EINVAL, "a folder into itself: EINVAL")
    write(v.p("x1"), b"1")
    write(v.p("x2"), b"2")
    check(renameat2(v.p("x1"), v.p("x2"), 2) == errno.EINVAL, "RENAME_EXCHANGE: EINVAL")       # 2: exchange
    check(renameat2(v.p("x1"), v.p("x2"), 1) == errno.EEXIST, "RENAME_NOREPLACE over a file: EEXIST")
    check(renameat2(v.p("x1"), v.p("x3"), 1) == 0 and read(v.p("x3")) == b"1", "RENAME_NOREPLACE to a new name")

    # unlink and rmdir
    check(errno_of(os.rmdir, v.p("full")) == errno.ENOTEMPTY, "rmdir of a folder with entries: ENOTEMPTY")
    check(errno_of(os.unlink, v.p("full")) == errno.EISDIR, "unlink of a folder: EISDIR")
    check(errno_of(os.rmdir, v.p("full", "x")) == errno.ENOTDIR, "rmdir of a file: ENOTDIR")
    os.unlink(v.p("full", "x"))
    os.rmdir(v.p("full"))
    check(not os.path.exists(v.p("full")), "unlink and rmdir")
    check(errno_of(os.stat, v.p("nothing")) == errno.ENOENT, "ENOENT")
    check(errno_of(os.mkdir, v.p("x3", "sub")) == errno.ENOTDIR, "a file as a folder: ENOTDIR")


def test_mapping(v, uid, gid, umask):
    """Inodes, owner, mode, the locked flag, dates, statfs."""
    check(os.stat(v.mnt).st_ino == 1, "the root's inode is 1")
    write(v.p("m"), b"m")
    os.mkdir(v.p("md"))
    st = os.stat(v.p("m"))
    check(st.st_ino >= 16, "a file's inode is its ID (16 up)")
    check(st.st_uid == uid and st.st_gid == gid, "owner and group are the mount's")
    check(stat.S_IMODE(st.st_mode) == 0o777 & ~umask, "mode 0777 less umask: %o" % st.st_mode)
    check(stat.S_ISDIR(os.stat(v.p("md")).st_mode), "a folder is a directory")
    check(st.st_nlink == 1, "a file's link count is 1")

    # chmod a-w sets LOCKED (the write bits clear), u+w clears it; other bits are the mount's
    os.chmod(v.p("m"), 0o444)
    check(stat.S_IMODE(os.stat(v.p("m")).st_mode) == (0o777 & ~umask) & ~0o222, "chmod a-w: the write bits clear")
    os.chmod(v.p("m"), 0o644)
    check(stat.S_IMODE(os.stat(v.p("m")).st_mode) == 0o777 & ~umask, "chmod u+w: locked cleared")
    fd = os.open(v.p("ro-made"), os.O_CREAT | os.O_WRONLY, 0o444)
    os.write(fd, b"written through the descriptor that made it")
    os.close(fd)
    check(stat.S_IMODE(os.stat(v.p("ro-made")).st_mode) & 0o222 == 0, "made with no write bit: locked")
    check(errno_of(os.chown, v.p("m"), uid + 1, -1) == errno.EPERM, "chown to another owner: EPERM")
    os.chown(v.p("m"), uid, gid)                    # to the mount's own: allowed, nothing changes

    # dates: two-second steps, local time; atime and mtime set through setattr
    t = 1700000001                                  # an odd second
    os.utime(v.p("m"), (t + 100, t))
    st = os.stat(v.p("m"))
    check(st.st_mtime == t - 1 and st.st_atime == t + 99, "utime at two-second steps: %d %d" % (st.st_mtime, st.st_atime))
    os.utime(v.p("m"), (100, 100))                  # before 1980: clamped
    check(os.stat(v.p("m")).st_mtime == time.mktime((1980, 1, 1, 0, 0, 0, 0, 0, -1)), "a date before 1980 clamps")
    before = time.time()
    write(v.p("m"), b"touched")
    check(abs(os.stat(v.p("m")).st_mtime - before) <= 3, "a write sets the modification date")

    s = os.statvfs(v.mnt)
    check(s.f_namemax == 255 and s.f_blocks > 0 and 0 < s.f_bfree <= s.f_blocks, "statfs")
    free0 = s.f_bfree
    write(v.p("statfs-file"), bytes(1024 * 1024))
    check(os.statvfs(v.mnt).f_bfree < free0, "statfs's free blocks fall with a write")
    os.unlink(v.p("statfs-file"))

    check(errno_of(os.setxattr, v.p("m"), "user.x", b"1") in (errno.ENOTSUP, errno.EOPNOTSUPP),
          "an extended attribute the volume doesn't map: ENOTSUP")


def test_refusals(v):
    """What a volume refuses, with the errno the design gives each."""
    write(v.p("target"), b"t")
    check(errno_of(os.link, v.p("target"), v.p("hard")) == errno.EPERM, "a hard link: EPERM")
    check(errno_of(os.symlink, "target", v.p("soft")) == errno.EPERM, "a symbolic link: EPERM")
    check(errno_of(os.mkfifo, v.p("fifo")) == errno.EPERM, "a FIFO: EPERM")
    check(errno_of(os.mknod, v.p("dev"), stat.S_IFCHR | 0o600, os.makedev(1, 3)) == errno.EPERM,
          "a device file: EPERM")
    check(errno_of(write, v.p("a:b"), b"") == errno.EILSEQ, "':' in a name: EILSEQ")
    check(errno_of(write, v.p("tab\there"), b"") == errno.EILSEQ, "a control character: EILSEQ")
    check(errno_of(write, v.p("euro€"), b"") == errno.EILSEQ, "a character outside Latin-1: EILSEQ")
    check(errno_of(os.mkdir, v.p("\U0001F600")) == errno.EILSEQ, "an emoji: EILSEQ")
    check(errno_of(write, v.p("nb sp"), b"") == errno.EILSEQ, "the no-break space: EILSEQ")
    check(errno_of(write, v.p("x" * 256), b"") == errno.ENAMETOOLONG, "256 characters: ENAMETOOLONG")
    check(errno_of(write, v.p("é" * 128), b"") == errno.ENAMETOOLONG, "128 é, 256 UTF-8 bytes: ENAMETOOLONG")
    write(v.p("é" * 127), b"ok")
    check(read(v.p("é" * 127)) == b"ok", "127 é (254 bytes) is a name")
    write(v.p("x" * 255), b"ok")
    check(os.path.exists(v.p("x" * 255)), "255 characters is a name")
    write(v.p("Readme"), b"r")
    check(errno_of(os.open, v.p("README"), os.O_CREAT | os.O_EXCL | os.O_WRONLY) == errno.EEXIST,
          "a name differing only by case: EEXIST")
    check(errno_of(os.mkdir, v.p("readme")) == errno.EEXIST, "mkdir of a case-variant: EEXIST")
    check(read(v.p("README")) == b"r", "a lookup ignores case")
    check(os.listdir(v.mnt).count("Readme") == 1, "the case as typed is kept")
    check(errno_of(os.mkdir, v.p(".oofs-orphans")) == errno.EPERM, "the driver's own name at the root: EPERM")


def test_orphans(v):
    """A file unlinked while open stays readable until its last close, then goes; fsck finds nothing left."""
    write(v.p("open-file"), b"still here" * 1000)
    f = open(v.p("open-file"), "rb")
    os.unlink(v.p("open-file"))
    check(not os.path.exists(v.p("open-file")), "unlinked: gone from its folder")
    check(".oofs-orphans" not in os.listdir(v.mnt), "the orphan folder isn't listed")
    check(f.read() == b"still here" * 1000, "an unlinked file reads until closed")
    check(os.fstat(f.fileno()).st_nlink == 0, "its link count is 0")
    f.close()
    # replaced by a rename while open
    write(v.p("victim"), b"old")
    write(v.p("winner"), b"new")
    f = open(v.p("victim"), "rb")
    os.rename(v.p("winner"), v.p("victim"))
    check(f.read() == b"old" and read(v.p("victim")) == b"new", "a file replaced while open keeps its bytes")
    f.close()


def test_xattrs(v):
    """F5: the user.oofs.* attributes, the attribute stream's items, types by extension, and the refusals."""
    os.mkdir(v.p("x"))
    write(v.p("x", "notes.txt"), b"text")
    write(v.p("x", "data"), b"\0")
    write(v.p("x", "song.tmp"), b"psid")
    f = v.p("x", "notes.txt")

    # types by extension, on create and on a rename
    check(xget(f, "user.oofs.type") == b"TEXT", "a .txt file made is TEXT")
    check(xget(v.p("x", "data"), "user.oofs.type") == b"BINA", "a file with no extension is BINA")
    check(xget(f, "user.oofs.creator") == errno.ENODATA, "no creator: ENODATA")
    os.rename(v.p("x", "song.tmp"), v.p("x", "song.sid"))
    check(xget(v.p("x", "song.sid"), "user.oofs.type") == b"SIDF",
          "renamed from .tmp to .sid: the type the old extension gave follows the new one")
    os.setxattr(v.p("x", "song.sid"), "user.oofs.type", b"mydb")
    os.rename(v.p("x", "song.sid"), v.p("x", "song.txt"))
    check(xget(v.p("x", "song.txt"), "user.oofs.type") == b"mydb", "a type given is kept on a rename")
    os.setxattr(f, "user.oofs.type", b"ZIP")
    check(xget(f, "user.oofs.type") == b"ZIP ", "a short code is padded with spaces")
    check(xerr(os.setxattr, f, "user.oofs.type", b"TOOLONG") == errno.E2BIG, "a code past 4 bytes: E2BIG")
    os.setxattr(f, "user.oofs.creator", b"OODS")
    check(xget(f, "user.oofs.creator") == b"OODS", "a creator set")
    os.removexattr(f, "user.oofs.creator")
    check(xget(f, "user.oofs.creator") == errno.ENODATA, "a creator removed")
    os.setxattr(f, "user.oofs.type", b"TEXT")

    # items
    os.setxattr(f, "user.oofs.a.CMNT", b"a comment")
    os.setxattr(f, "user.oofs.a.app1", b"")
    check(xget(f, "user.oofs.a.CMNT") == b"a comment", "an item set and read")
    check(xget(f, "user.oofs.a.app1") == b"", "an empty item")
    check(xget(f, "user.oofs.a.NONE") == errno.ENODATA, "no such item: ENODATA")
    big = os.urandom(65536)
    os.setxattr(f, "user.oofs.a.PREV", big)
    check(xget(f, "user.oofs.a.PREV") == big, "an item at the limit, 65,536 bytes")
    check(xerr(os.setxattr, f, "user.oofs.a.PREV", big + b"x") == errno.E2BIG, "an item past the limit: E2BIG")
    r, e = getxattr_sized(f, "user.oofs.a.CMNT", 4)
    check(r == -1 and e == errno.ERANGE, "a buffer too small: ERANGE")
    r, e = getxattr_sized(f, "user.oofs.a.CMNT", 0)
    check(r == 9, "a size asked: the value's length")
    check(xerr(os.setxattr, f, "user.oofs.a.CMNT", b"x", os.XATTR_CREATE) == errno.EEXIST, "XATTR_CREATE: EEXIST")
    check(xerr(os.setxattr, f, "user.oofs.a.NEW", b"x", os.XATTR_REPLACE) == errno.ENODATA,
          "XATTR_REPLACE of none: ENODATA")
    check(xerr(os.setxattr, f, "user.oofs.a.TOOLONG", b"x") == errno.EINVAL, "an item's tag past 4: EINVAL")
    os.removexattr(f, "user.oofs.a.PREV")
    check(xerr(os.removexattr, f, "user.oofs.a.PREV") == errno.ENODATA, "removed twice: ENODATA")

    # flags, with their rules; LOCKED shows as the write bits
    os.setxattr(f, "user.oofs.flags", b"hidden,archived")
    check(xget(f, "user.oofs.flags") == b"hidden,archived", "flags set as words")
    check(xerr(os.setxattr, f, "user.oofs.flags", b"shiny") == errno.EINVAL, "a word that isn't a flag: EINVAL")
    check(xerr(os.setxattr, f, "user.oofs.flags", b"bundle") == errno.EINVAL, "bundle on a file: EINVAL")
    check(xerr(os.setxattr, f, "user.oofs.flags", b"customicon") == errno.EINVAL, "customicon with no ICON: EINVAL")
    os.setxattr(f, "user.oofs.a.ICON", b"pixels")
    os.setxattr(f, "user.oofs.flags", b"customicon,locked")
    check(os.stat(f).st_mode & 0o222 == 0, "locked by user.oofs.flags: the write bits clear")
    os.removexattr(f, "user.oofs.a.ICON")
    check(xget(f, "user.oofs.flags") == b"locked", "ICON removed: customicon cleared")
    os.setxattr(f, "user.oofs.flags", b"")
    check(xget(f, "user.oofs.flags") == errno.ENODATA and os.stat(f).st_mode & 0o200,
          "no flags: ENODATA, and writable again")
    os.setxattr(v.p("x"), "user.oofs.flags", b"bundle")
    check(xget(v.p("x"), "user.oofs.flags") == b"bundle", "bundle on a folder")
    os.removexattr(v.p("x"), "user.oofs.flags")

    # Finder info, the creation and backup dates
    fi = bytes(range(1, 33))
    os.setxattr(f, "user.oofs.finder", fi)
    check(xget(f, "user.oofs.finder") == fi, "Finder info, 32 bytes as they are")
    check(xerr(os.setxattr, f, "user.oofs.finder", fi + b"x") == errno.E2BIG, "Finder info past 32: E2BIG")
    crt = xget(f, "user.oofs.crtime")
    check(isinstance(crt, bytes) and len(crt) == 19, "a creation date as text: %r" % (crt,))
    os.setxattr(f, "user.oofs.crtime", b"2001-02-03 04:05:07")
    check(xget(f, "user.oofs.crtime") == b"2001-02-03 04:05:06", "the creation date set, at two-second steps")
    check(xerr(os.setxattr, f, "user.oofs.crtime", b"soon") == errno.EINVAL, "a date that isn't one: EINVAL")
    check(xget(f, "user.oofs.backup") == errno.ENODATA, "no backup date")
    os.setxattr(f, "user.oofs.backup", b"2026-12-03 10:00:00")
    check(xget(f, "user.oofs.backup") == b"2026-12-03 10:00:00", "the backup date set")
    check(len(xget(f, "user.oofs.a.BKUP")) == 4, "the backup date is the item BKUP")

    # the change counter: a folder's, read only, not listed
    c0 = int(xget(v.p("x"), "user.oofs.change"))
    write(v.p("x", "new"), b"")
    check(int(xget(v.p("x"), "user.oofs.change")) > c0, "a folder's change counter moves with an entry")
    check(xerr(os.setxattr, v.p("x"), "user.oofs.change", b"1") == errno.EPERM, "the counter is read only")
    check(xget(f, "user.oofs.change") == errno.ENODATA, "a file has no change counter")

    # the list: items first, the flags last; change not listed
    os.setxattr(f, "user.oofs.flags", b"archived")
    names = os.listxattr(f)
    check(names == ["user.oofs.a.BKUP", "user.oofs.a.CMNT", "user.oofs.a.app1", "user.oofs.type",
                    "user.oofs.finder", "user.oofs.crtime", "user.oofs.backup", "user.oofs.flags"],
          "listxattr's names and order: %r" % (names,))
    check("user.oofs.change" not in os.listxattr(v.p("x")), "a folder's counter isn't listed")

    # refusals: other names and namespaces
    check(xget(f, "user.other") == errno.ENODATA, "an unmapped user.* name: ENODATA")
    check(xerr(os.setxattr, f, "user.other", b"x") == errno.ENOTSUP, "an unmapped user.* name set: ENOTSUP")
    check(xerr(os.setxattr, f, "trusted.x", b"x") == errno.ENOTSUP, "trusted.*: ENOTSUP")
    check(xerr(os.setxattr, f, "security.x", b"x") == errno.ENOTSUP, "security.*: ENOTSUP")
    check(xget(f, "trusted.x") == errno.ENOTSUP, "trusted.* read: ENOTSUP")

    # setfattr and getfattr
    r = subprocess.run(["setfattr", "-n", "user.oofs.a.CMNT", "-v", "from setfattr", f], capture_output=True,
                       text=True)
    check(r.returncode == 0, "setfattr: %s" % r.stderr)
    r = subprocess.run(["getfattr", "--only-values", "-n", "user.oofs.a.CMNT", f], capture_output=True)
    check(r.returncode == 0 and r.stdout == b"from setfattr", "getfattr reads it: %r" % r.stdout)
    r = subprocess.run(["getfattr", "-d", "-m", "-", f], capture_output=True, text=True)
    check(r.returncode == 0 and 'user.oofs.type="TEXT"' in r.stdout and 'user.oofs.a.CMNT="from setfattr"' in r.stdout
          and "user.oofs.flags" not in r.stdout, "getfattr -d dumps them (an item set cleared archived): %r" % r.stdout)
    r = subprocess.run(["setfattr", "-x", "user.oofs.a.CMNT", f], capture_output=True, text=True)
    check(r.returncode == 0 and xget(f, "user.oofs.a.CMNT") == errno.ENODATA, "setfattr -x removes")
    r = subprocess.run(["getfattr", "-n", "user.oofs.a.NONE", f], capture_output=True, text=True)
    check(r.returncode != 0 and "No such attribute" in r.stderr, "getfattr of none: %r" % r.stderr)


def test_volume(bindir, tmp):
    uid, gid, umask = 1234, 2345, 0o027
    v = Vol(bindir, tmp, "smoke")
    v.mount("uid=%d" % uid, "gid=%d" % gid, "umask=%o" % umask)
    try:
        test_files(v)
        test_mapping(v, uid, gid, umask)
        test_refusals(v)
        test_orphans(v)
        test_xattrs(v)
        r = v.mount(expect=1)
        check(r.returncode != 0 and "in use" in r.stderr, "a second mount of the image is refused: %r" % r.stderr)
        r = v.fsck()
        check(r.returncode == 8 and "in use" in r.stderr, "fsck.oofs refuses a mounted image")
        fsync(v.p("docs"))
    finally:
        v.unmount()
    r = v.fsck()
    check(r.returncode == 0, "fsck.oofs clean after the smoke test: %s%s" % (r.stdout, r.stderr))

    # mounted again: everything is still there
    v.mount()
    check(os.path.exists(v.p("a", "b", "c", "f0.bin")) and os.listdir(v.p("order"))[0] == "apple",
          "a second mount sees the first's work")
    check(not os.path.exists(v.p(".oofs-orphans")), "no orphan folder left")
    v.unmount()
    check(v.fsck().returncode == 0, "fsck clean after a second mount")


def test_options(bindir, tmp):
    v = Vol(bindir, tmp, "opts")
    v.mount()
    write(v.p("f"), b"data")
    os.utime(v.p("f"), (1000000000, 1000000000))    # an old access date
    v.unmount()

    # read-only: reads work, nothing writes, and the image is unchanged
    before = read(v.img)
    v.mount("ro")
    check(read(v.p("f")) == b"data", "ro: reads")
    check(errno_of(write, v.p("g"), b"") == errno.EROFS, "ro: create is EROFS")
    check(errno_of(os.unlink, v.p("f")) == errno.EROFS, "ro: unlink is EROFS")
    check(xget(v.p("f"), "user.oofs.type") == b"BINA", "ro: an attribute reads")
    check(xerr(os.setxattr, v.p("f"), "user.oofs.a.CMNT", b"x") == errno.EROFS, "ro: setxattr is EROFS")
    v.unmount()
    check(read(v.img) == before, "ro: the image is unchanged")

    # noatime: a read leaves the access date
    v.mount("noatime")
    a0 = os.stat(v.p("f")).st_atime
    read(v.p("f"))
    v.unmount()
    v.mount()
    check(os.stat(v.p("f")).st_atime == a0, "noatime: the access date stays")
    read(v.p("f"))
    v.unmount()
    v.mount()
    check(os.stat(v.p("f")).st_atime > a0, "relatime without noatime: a read of an old access date writes it")
    v.unmount()
    check(v.fsck().returncode == 0, "fsck clean after the option mounts")


def daemon_pid(img):
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                argv = f.read().split(b"\0")
        except OSError:
            continue
        if argv and argv[0].endswith(b"oofs-fuse") and img.encode() in argv:
            return int(pid)
    return 0


def kill_daemon(v):
    pid = daemon_pid(v.img)
    check(pid != 0, "found the daemon")
    if pid:
        os.kill(pid, signal.SIGKILL)
        time.sleep(0.5)
    subprocess.run(["fusermount3", "-u", v.mnt])    # the kernel's side of the dead mount
    v.mounted = False
    v.wait_free()


def errors_of(r):
    return [l for l in r.stdout.splitlines() + r.stderr.splitlines() if l.startswith("error:")]


def killed_ok(v, what, files):
    """After the daemon is killed: fsck finds only CLEAN clear (the intent log viewed as the mount will replay
    it); the mount replays, every call that returned is there, and after a clean unmount fsck is clean."""
    r = v.fsck()
    errs = errors_of(r)
    check(r.returncode == 4 and len(errs) == 1 and "CLEAN" in errs[0],
          "%s: fsck finds only CLEAN clear (%d: %s)" % (what, r.returncode, errs))
    r = v.mount()
    check("not unmounted cleanly" in r.stderr and "replayed" in r.stderr, "%s: the mount says: %r" % (what, r.stderr))
    for name, data in files.items():
        got = read(v.p(name)) if os.path.exists(v.p(name)) else None
        check(got == data, "%s: %s is as written (%s)" % (what, name, "missing" if got is None else len(got)))
    v.unmount()
    r = v.fsck()
    check(r.returncode == 0, "%s: after the mount and a clean unmount, fsck clean (%s%s)" % (what, r.stdout, r.stderr))


def test_unclean(bindir, tmp):
    """The daemon killed at a few points (F6): after an fsync; after writes, a rename over a file, a folder made
    and items set with nothing synced; and in the middle of a stream of writes. A killed daemon loses nothing it
    wrote to the image, so every call that returned is there after the next mount replays the intent log, and
    fsck.oofs finds only CLEAN clear before it and nothing after."""
    v = Vol(bindir, tmp, "unclean")
    v.mount()
    files = {"before": os.urandom(200000)}
    write(v.p("before"), files["before"])
    fsync(v.p("before"))
    kill_daemon(v)
    killed_ok(v, "killed after fsync", files)

    v.mount()
    files["unsynced"] = os.urandom(300000)
    write(v.p("unsynced"), files["unsynced"])
    write(v.p("target.txt"), b"old")
    write(v.p("new.txt"), b"replacement")
    os.rename(v.p("new.txt"), v.p("target.txt"))
    files["target.txt"] = b"replacement"
    os.mkdir(v.p("folder"))
    files["folder/inner"] = b"x" * 5000
    write(v.p("folder", "inner"), files["folder/inner"])
    os.setxattr(v.p("folder", "inner"), "user.oofs.a.CMNT", b"a comment")
    with open(v.p("before"), "r+b") as f:
        f.truncate(1000)
    files["before"] = files["before"][:1000]
    kill_daemon(v)
    killed_ok(v, "killed with nothing synced", files)
    v.mount()
    check(os.getxattr(v.p("folder", "inner"), "user.oofs.a.CMNT") == b"a comment", "the item set is there")
    check(not os.path.exists(v.p("new.txt")), "the renamed file's old name is gone")
    v.unmount()

    # killed while a writer is in the middle of its writes: what it wrote may stop anywhere, the volume is whole
    v.mount()
    w = subprocess.Popen([sys.executable, "-I", "-c",
                          "import os,sys\n"
                          "p=sys.argv[1]\n"
                          "for i in range(100000):\n"
                          "    open(os.path.join(p, 'w%d' % (i % 50)), 'ab').write(os.urandom(3000))\n",
                          v.mnt], stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    kill_daemon(v)
    w.wait()
    killed_ok(v, "killed in the middle of writes", {"before": files["before"]})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True, help="the build directory holding oofs-fuse, mkfs.oofs and fsck.oofs")
    args = ap.parse_args()
    bindir = os.path.abspath(args.bin)
    tmp = tempfile.mkdtemp(prefix="oofs-fuse-")
    try:
        test_volume(bindir, tmp)
        test_options(bindir, tmp)
        test_unclean(bindir, tmp)
    finally:
        for name in os.listdir(tmp):
            p = os.path.join(tmp, name)
            if name.endswith(".mnt"):
                subprocess.run(["fusermount3", "-u", "-q", p], capture_output=True)
        shutil.rmtree(tmp, ignore_errors=True)
    print("test_fuse (%s): %d checks, %d failed" % (args.bin, count, len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
