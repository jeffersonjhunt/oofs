#!/bin/sh
# fuse-tests.sh: oofs-fuse's tests, run INSIDE tools/docker's container by tools/fuse-check.sh (not on the host:
# it mounts file systems as root). The source is in /src; each part makes its own volume and ends with fsck.oofs
# clean.
#
#   smoke      tests/test_fuse.py on both builds (rel, and san: address and undefined sanitizers)
#   pjdfstest  POSIX conformance, against tests/pjdfstest-expected.txt's expected failures
#   fsx        random reads, writes and truncates against a copy in memory: five fsx runs of 20,000 operations
#   fsx-small1, fsx-small2, fsx-flush, fsx-big, fsx-direct
#              fsx at length, a million operations a run, each part a run of its own (about half an hour each on
#              the runner; oofs issue 25), not in the default list: seed 1's and seed 2's small files, seed 4's
#              through the page cache flushed after each operation, seed 3's big file through the cache, and
#              seed 5's big file past it (O_DIRECT)
#   workloads  git clone of this repository from a bundle, building it on the volume and running its tests;
#              unpacking cc65's source tarball and comparing it; deleting the unpacked tree
#   cc65-lib1, cc65-lib2
#              the workloads, and half of cc65's build on the volume before the delete, each a run of its own
#              (cc65's whole build was about an hour on the runner; oofs issues 23 and 25), not in the default
#              list. cc65-lib1 builds the compiler, assembler and linker (make bin), the utilities (make util)
#              and the first half of the libraries' targets, runs the compiler, and compiles and links a
#              program for the C64; cc65-lib2 builds the other half of the libraries' targets, with a compiler
#              built off the volume. Together they build what cc65's make all does
#   xattrs     extended attributes kept by real programs: a tree with types, items, flags, Finder info and dates
#              copied with cp -a on the volume, and through tar --xattrs to a second volume; getfattr's dumps the same
#              (but ARCHIVED after tar, which writes a file's data after its attributes)
#   single     (F7) such a tree, with a bundle, packed by oofs into an OO-Single file and unpacked onto a second
#              volume: getfattr's dumps the same (ARCHIVED too), the bytes the same, and each file's attributes the
#              values oofs info gives
set -eu
cc65=""
parts=""
for a in "$@"; do
    case "$a" in
    cc65-lib1|cc65-lib2) cc65=${a#cc65-}; case " $parts " in *" workloads "*) ;; *) parts="$parts workloads" ;; esac ;;
    workloads) case " $parts " in *" workloads "*) ;; *) parts="$parts workloads" ;; esac ;;
    smoke|pjdfstest|fsx|fsx-small1|fsx-small2|fsx-flush|fsx-big|fsx-direct|xattrs|single) parts="$parts $a" ;;
    *) echo "fuse-tests.sh: unknown argument $a" >&2; exit 16 ;;
    esac
done
[ -n "$parts" ] || parts="smoke pjdfstest fsx workloads xattrs single"

cd /src
R=/src/build/rel
W=/work
MNT=$W/mnt
mkdir -p "$W" "$MNT"
mounted=""
peaked=""

cleanup() {
    if [ -n "$mounted" ]; then
        fusermount3 -u "$mounted" 2>/dev/null || true
    fi
    # the container's peak memory (its cgroup's, page cache included): a figure reported for its cap in
    # tools/fuse-check.sh, not checked (oofs issue 29)
    if [ -z "$peaked" ] && [ -r /sys/fs/cgroup/memory.peak ]; then
        peaked=1
        printf 'fuse-tests.sh: the container'"'"'s peak memory %s MiB (memory.max %s)\n' \
            "$(( $(cat /sys/fs/cgroup/memory.peak) / 1048576 ))" "$(cat /sys/fs/cgroup/memory.max 2>/dev/null || echo unknown)"
    fi
}
trap cleanup EXIT
trap 'cleanup; exit 130' INT TERM

step() { printf '\n== %s\n' "$*"; }
# the builds' workers: the smaller of nproc and the container's CPU cap (cgroup v2's cpu.max, quota over period,
# rounded up), as ooe-6502's tools/check.sh has it. nproc is the host's 24 on the runner's build hosts, and
# tools/fuse-check.sh caps the container at 12 (oofs issue 29)
cores() {
    n=$(nproc)
    if [ -r /sys/fs/cgroup/cpu.max ] && read -r q p </sys/fs/cgroup/cpu.max && [ "$q" != max ]; then
        case $q$p in *[!0-9]*) ;; *) [ "$p" -gt 0 ] && c=$(((q + p - 1) / p)) && [ "$c" -ge 1 ] && [ "$c" -lt "$n" ] && n=$c ;; esac
    fi
    echo "$n"
}
J=$(cores)
elapsed() { printf '   (%ss)\n' "$(( $(date +%s) - $1 ))"; }

vol() {         # vol IMAGE SIZE: a new volume
    rm -f "$1"
    "$R/mkfs.oofs" -q -s "$2" -L Test "$1"
}
mnt() {         # mnt IMAGE [OPTIONS]: mounted on $MNT
    img=$1
    shift
    "$R/oofs-fuse" "$@" "$img" "$MNT"
    mounted=$MNT
}
umnt() {        # umnt IMAGE: unmounted, and the daemon gone (its lock on the image released)
    fusermount3 -u "$MNT"
    mounted=""
    flock -w 60 "$1" true
}
clean() {       # clean IMAGE WHAT: fsck.oofs finds it clean
    if ! "$R/fsck.oofs" "$1"; then
        echo "FAIL: fsck.oofs after $2" >&2
        exit 1
    fi
}

step "build: liboofs, the tools and oofs-fuse (rel; san for the smoke test); the builds on the volume with $J workers"
t0=$(date +%s)
make --no-print-directory -s VARIANT=rel bins fusebin
case "$parts" in *smoke*) make --no-print-directory -s VARIANT=san bins fusebin ;; esac
"$R/oofs-fuse" --version
elapsed "$t0"

for part in $parts; do
case "$part" in
smoke)
    step "smoke: tests/test_fuse.py (rel, san)"
    t0=$(date +%s)
    python3 -I tests/test_fuse.py --bin build/rel
    python3 -I tests/test_fuse.py --bin build/san
    elapsed "$t0"
    ;;

pjdfstest)
    step "pjdfstest (expected failures: tests/pjdfstest-expected.txt)"
    t0=$(date +%s)
    vol "$W/pjd.oofs" 256M
    mnt "$W/pjd.oofs" -o umask=022
    mkdir "$MNT/pjd"
    rm -rf "$W/pjd-out"
    mkdir -p "$W/pjd-out"
    for t in $(cd /opt/pjdfstest/tests && find . -name '*.t' | sort); do
        out="$W/pjd-out/$(echo "$t" | sed 's|^\./||; s|/|--|g').tap"
        (cd "$MNT/pjd" && timeout 600 prove -v "/opt/pjdfstest/tests/$t") > "$out" 2>&1 || true
    done
    umnt "$W/pjd.oofs"
    clean "$W/pjd.oofs" pjdfstest
    python3 -I tests/pjdfstest_check.py "$W/pjd-out" tests/pjdfstest-expected.txt
    elapsed "$t0"
    ;;

fsx|fsx-small1|fsx-small2|fsx-flush|fsx-big|fsx-direct)
    if [ "$part" = fsx ]; then
        n=20000
        big=4194304
        runs="small1 small2 big flush direct"
    else
        n=1000000
        big=16777216
        runs=${part#fsx-}
    fi
    step "$part: reads, writes, truncates, mapped reads and writes, against a copy in memory ($runs; -N $n)"
    t0=$(date +%s)
    vol "$W/fsx.oofs" 256M
    mnt "$W/fsx.oofs"
    # no fallocate, hole punching, zero, collapse or insert range, clone, dedupe, copy or exchange range: the
    # driver has none of them (fsx would see EOPNOTSUPP)
    nofeat="-F -H -z -C -I -J -B -E -0"
    for run in $runs; do
        case $run in
        small1) fsx -q $nofeat -N "$n" -S 1 -l 1048576 -P "$W" "$MNT/fsx-small-1" ;;
        small2) fsx -q $nofeat -N "$n" -S 2 -l 1048576 -P "$W" "$MNT/fsx-small-2" ;;
        big) fsx -q $nofeat -N "$n" -S 3 -l "$big" -o 262144 -P "$W" "$MNT/fsx-big" ;;
        # through the page cache, flushed and invalidated after each operation; and with O_DIRECT, past it, so
        # that every read is the driver's (fsx's close-and-reopen, -c, needs drop_caches, which a container can't)
        flush) fsx -q $nofeat -N "$n" -S 4 -f -l 1048576 -P "$W" "$MNT/fsx-flush" ;;
        direct) fsx -q $nofeat -N "$n" -S 5 -Z -R -W -r 4096 -w 4096 -t 4096 -l "$big" -P "$W" "$MNT/fsx-direct" ;;
        esac
    done
    umnt "$W/fsx.oofs"
    clean "$W/fsx.oofs" "$part"
    elapsed "$t0"
    ;;

workloads)
    step "workloads: git clone, build and test oofs on the volume; untar cc65 and compare;$([ -n "$cc65" ] && echo " build cc65's $cc65;") delete the tree"
    t0=$(date +%s)
    vol "$W/work.oofs" 1G
    mnt "$W/work.oofs"
    git -c advice.detachedHead=false -c init.defaultBranch=main clone -q /src/oofs.bundle "$MNT/oofs"
    git -C "$MNT/oofs" fsck --full --no-progress
    [ -z "$(git -C "$MNT/oofs" status --porcelain)" ] || { echo "FAIL: git status after the clone" >&2; exit 1; }
    echo "   git clone and git fsck: clean ($(git -C "$MNT/oofs" ls-files | wc -l) files)"
    umnt "$W/work.oofs"
    clean "$W/work.oofs" "git clone"

    mnt "$W/work.oofs"
    tar -xJf /opt/cc65.tar.xz -C "$MNT" --no-same-owner
    mkdir -p "$W/ref"
    rm -rf "$W/ref/cc65"
    tar -xJf /opt/cc65.tar.xz -C "$W/ref"
    diff -r "$W/ref/cc65" "$MNT/cc65"
    echo "   cc65's tarball unpacked: $(find "$MNT/cc65" -type f | wc -l) files, the same as on the container's disk"
    umnt "$W/work.oofs"
    clean "$W/work.oofs" "untar"

    mnt "$W/work.oofs"
    # each build on the volume has a bound, so a hang in the driver ends here, with the log's tail, and not when
    # the job is cut off (oofs issue 25)
    timeout -k 1m 10m make -C "$MNT/oofs" --no-print-directory -s -j"$J" VARIANT=rel bins \
        >"$W/oofs-build.log" 2>&1 || { rc=$?; tail -40 "$W/oofs-build.log"; echo "FAIL: oofs's build on the volume (exit $rc; 124 is the bound)" >&2; exit 1; }
    (cd "$MNT/oofs" && timeout -k 1m 10m sh -c 'build/rel/unit >/dev/null && build/rel/btree >/dev/null && build/rel/files >/dev/null') \
        || { echo "FAIL: oofs's unit tests on the volume (exit $?; 124 is the bound)" >&2; exit 1; }
    echo "   oofs built on the volume, and its unit tests passed there"
    built="building oofs"
    # cc65's libraries in two halves by target, about the same number of files each (oofs issue 25); lib2's are
    # every target of libsrc's TARGETS not in lib1's, so that the two halves are the whole of its make lib
    lib1="apple2 atari atmos c64 c65 cbm510 creativision cx16 gamate geos-c-in geos-cbm kim1 lynx mega65 none
        osic1p pce plus4 sim65c02 vic20"
    if [ -n "$cc65" ]; then
        all=$(printf 'targets:\n\t@echo $(TARGETS)\n' | make -s -C "$MNT/cc65/libsrc" -f Makefile -f - targets)
        lib2=""
        for t in $all; do
            case " $(echo $lib1) " in *" $t "*) ;; *) lib2="$lib2 $t" ;; esac
        done
    fi
    if [ "$cc65" = lib1 ]; then
        # cc65's compiler, assembler and linker (its src/), its utilities (util/) and half of its libraries
        # (libsrc/) built on the volume: with lib2's half, cc65's make all, whose doc and samples build nothing
        t1=$(date +%s)
        timeout -k 1m 70m sh -c 'make -C "$1" -s -j"$3" bin util && make -C "$1/libsrc" -s -j"$3" $2' \
            cc65-lib1 "$MNT/cc65" "$(echo $lib1)" "$J" >"$W/cc65-build.log" 2>&1 \
            || { rc=$?; tail -40 "$W/cc65-build.log"; echo "FAIL: cc65's build on the volume (exit $rc; 124 is the bound)" >&2; exit 1; }
        "$MNT/cc65/bin/cc65" --version
        printf 'int main(void) { return 0; }\n' > "$MNT/t.c"
        "$MNT/cc65/bin/cl65" -t c64 -o "$MNT/t.prg" "$MNT/t.c"
        echo "   cc65's compiler, utilities and libraries for $(echo $lib1 | wc -w) targets built on the volume in $(( $(date +%s) - t1 ))s ($(find "$MNT/cc65" -type f | wc -l) files), and it compiles"
        built="building oofs and the first half of cc65"
    elif [ "$cc65" = lib2 ]; then
        # the other half of cc65's libraries built on the volume; their tools are a compiler built on the
        # container's disk, put into the tree's bin/ where lib1's build would leave it
        mkdir -p "$W/host"
        rm -rf "$W/host/cc65"
        tar -xJf /opt/cc65.tar.xz -C "$W/host"
        timeout -k 1m 20m make -C "$W/host/cc65" -s -j"$J" bin >"$W/cc65-host.log" 2>&1 \
            || { rc=$?; tail -40 "$W/cc65-host.log"; echo "FAIL: cc65's make bin off the volume (exit $rc; 124 is the bound)" >&2; exit 1; }
        mkdir -p "$MNT/cc65/bin"
        cp "$W/host/cc65/bin/"* "$MNT/cc65/bin/"
        [ -n "$lib2" ] || { echo "FAIL: no targets left for cc65-lib2" >&2; exit 1; }
        t1=$(date +%s)
        timeout -k 1m 70m make -C "$MNT/cc65/libsrc" -s -j"$J" $lib2 >"$W/cc65-build.log" 2>&1 \
            || { rc=$?; tail -40 "$W/cc65-build.log"; echo "FAIL: cc65's libraries on the volume (exit $rc; 124 is the bound)" >&2; exit 1; }
        echo "   cc65's libraries for $(echo $lib2 | wc -w) targets built on the volume in $(( $(date +%s) - t1 ))s ($(find "$MNT/cc65" -type f | wc -l) files)"
        built="building oofs and the second half of cc65"
    fi
    umnt "$W/work.oofs"
    clean "$W/work.oofs" "$built"

    # a mass of unlinks and frees, which neither build does (oofs issue 23)
    mnt "$W/work.oofs"
    n=$(find "$MNT/cc65" | wc -l)
    rm -r "$MNT/cc65"
    [ ! -e "$MNT/cc65" ] || { echo "FAIL: the cc65 tree is still there after rm -r" >&2; exit 1; }
    echo "   cc65's tree deleted from the volume ($n entries)"
    umnt "$W/work.oofs"
    clean "$W/work.oofs" "rm -r"
    elapsed "$t0"
    ;;
xattrs)
    step "xattrs: cp -a on the volume, and tar --xattrs to another, keep every user.oofs.* attribute"
    t0=$(date +%s)
    vol "$W/xa.oofs" 64M
    mnt "$W/xa.oofs"
    S=$MNT/src
    mkdir -p "$S/Docs.app/RES" "$S/empty"
    printf 'plain text\n' > "$S/readme.txt"
    head -c 300000 /dev/urandom > "$S/Docs.app/RES/blob.bin"
    printf 'sid' > "$S/tune.sid"
    printf 'x' > "$S/locked.c"
    printf 'pic' > "$S/icon.png"
    setfattr -n user.oofs.flags -v bundle "$S/Docs.app"
    setfattr -n user.oofs.type -v APPL "$S/Docs.app"
    setfattr -n user.oofs.creator -v OODS "$S/Docs.app"
    setfattr -n user.oofs.a.CMNT -v "a bundle's comment" "$S/Docs.app"
    setfattr -n user.oofs.a.CMNT -v "read me first" "$S/readme.txt"
    setfattr -n user.oofs.finder -v 0x0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20 "$S/readme.txt"
    setfattr -n user.oofs.crtime -v "2001-02-03 04:05:06" "$S/readme.txt"
    setfattr -n user.oofs.backup -v "2026-12-01 12:00:00" "$S/readme.txt"
    setfattr -n user.oofs.flags -v archived "$S/readme.txt"
    setfattr -n user.oofs.creator -v OAMP "$S/tune.sid"
    setfattr -n user.oofs.a.PREV -v "0x$(head -c 40000 /dev/urandom | od -An -tx1 -v | tr -d ' \n')" "$S/tune.sid"
    setfattr -n user.oofs.a.ICON -v 0x00ff00ff "$S/icon.png"
    setfattr -n user.oofs.flags -v customicon,hidden "$S/icon.png"
    setfattr -n user.oofs.a.app1 -v "" "$S/empty"
    chmod a-w "$S/locked.c"
    dump() { (cd "$1" && getfattr -R -d -m - -e hex . 2>/dev/null); }
    dump "$S" > "$W/xa-src.txt"
    n=$(grep -c '^user\.oofs' "$W/xa-src.txt")
    grep -q 'user.oofs.flags=0x6c6f636b6564' "$W/xa-src.txt" || { echo "FAIL: locked.c's flags" >&2; exit 1; }

    cp -a "$S" "$MNT/copy"
    dump "$MNT/copy" > "$W/xa-copy.txt"
    diff "$W/xa-src.txt" "$W/xa-copy.txt" || { echo "FAIL: cp -a changed the attributes" >&2; exit 1; }
    diff -r "$S" "$MNT/copy"
    echo "   cp -a on the volume: $n attributes the same, and the bytes"
    tar --xattrs --xattrs-include='user.*' -cf "$W/xa.tar" -C "$MNT" src
    umnt "$W/xa.oofs"
    clean "$W/xa.oofs" "cp -a"

    vol "$W/xb.oofs" 64M
    mnt "$W/xb.oofs"
    tar --xattrs --xattrs-include='user.*' -xf "$W/xa.tar" -C "$MNT"
    dump "$MNT/src" > "$W/xa-tar.txt"
    # tar sets a file's attributes before it writes the data, and a data change clears ARCHIVED (the flag's rule):
    # readme.txt's flags, archived alone, are the one attribute a restore doesn't keep
    grep -v '^user\.oofs\.flags=0x6172636869766564$' "$W/xa-src.txt" > "$W/xa-src-noarc.txt"
    diff "$W/xa-src-noarc.txt" "$W/xa-tar.txt" || { echo "FAIL: tar --xattrs changed the attributes" >&2; exit 1; }
    echo "   tar --xattrs to a second volume: the same $((n - 1)) attributes, ARCHIVED cleared by the data's write"
    umnt "$W/xb.oofs"
    clean "$W/xb.oofs" "tar --xattrs"
    elapsed "$t0"
    ;;
single)
    step "single: a tree with a bundle packed by oofs and unpacked onto another volume; xattrs as oofs info says"
    t0=$(date +%s)
    vol "$W/sa.oofs" 64M
    mnt "$W/sa.oofs"
    S=$MNT/src
    mkdir -p "$S/Docs.app/RES" "$S/empty"
    printf 'NAME = Docs\nCREATOR = OODS\nCOMMAND = DOCS\nDOCTYPE = TEXT ext=TXT role=editor\n' > "$S/Docs.app/INFO"
    printf '\352\140' > "$S/Docs.app/DOCS.816"
    head -c 300000 /dev/urandom > "$S/Docs.app/RES/blob.bin"
    printf 'plain text\n' > "$S/readme.txt"
    printf 'sid' > "$S/tune.sid"
    printf 'x' > "$S/locked.c"
    printf 'pic' > "$S/icon.png"
    setfattr -n user.oofs.flags -v bundle "$S/Docs.app"
    setfattr -n user.oofs.type -v APPL "$S/Docs.app"
    setfattr -n user.oofs.creator -v OODS "$S/Docs.app"
    setfattr -n user.oofs.a.CMNT -v "a bundle's comment" "$S/Docs.app"
    setfattr -n user.oofs.a.CMNT -v "read me first" "$S/readme.txt"
    setfattr -n user.oofs.finder -v 0x0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20 "$S/readme.txt"
    setfattr -n user.oofs.crtime -v "2001-02-03 04:05:06" "$S/readme.txt"
    setfattr -n user.oofs.backup -v "2026-12-01 12:00:00" "$S/readme.txt"
    setfattr -n user.oofs.flags -v archived "$S/readme.txt"
    setfattr -n user.oofs.creator -v OAMP "$S/tune.sid"
    setfattr -n user.oofs.a.PREV -v "0x$(head -c 40000 /dev/urandom | od -An -tx1 -v | tr -d ' \n')" "$S/tune.sid"
    setfattr -n user.oofs.a.ICON -v 0x00ff00ff "$S/icon.png"
    setfattr -n user.oofs.flags -v customicon,hidden "$S/icon.png"
    setfattr -n user.oofs.a.app1 -v "" "$S/empty"
    chmod a-w "$S/locked.c"
    sdump() { (cd "$1" && getfattr -R -d -m - -e hex . 2>/dev/null); }
    sdump "$S" > "$W/sa.txt"
    umnt "$W/sa.oofs"
    clean "$W/sa.oofs" "the tree made"

    "$R/oofs" "$W/sa.oofs" bundle /src/Docs.app
    "$R/oofs" "$W/sa.oofs" pack /src "$W/src.oos"
    vol "$W/sb.oofs" 64M
    "$R/oofs" "$W/sb.oofs" unpack "$W/src.oos" /
    clean "$W/sb.oofs" "unpack"
    "$R/oofs" "$W/sb.oofs" bundle /src/Docs.app
    rm -rf "$W/sa-out" "$W/sb-out"
    "$R/oofs" "$W/sa.oofs" cp -r :/src "$W/sa-out"
    "$R/oofs" "$W/sb.oofs" cp -r :/src "$W/sb-out"
    diff -r "$W/sa-out" "$W/sb-out"
    for f in readme.txt tune.sid icon.png locked.c Docs.app empty; do
        "$R/oofs" "$W/sb.oofs" info -x "/src/$f" > "$W/sb-info-$f.txt"
    done
    mnt "$W/sb.oofs"
    sdump "$MNT/src" > "$W/sb.txt"
    diff "$W/sa.txt" "$W/sb.txt" || { echo "FAIL: pack and unpack changed the attributes" >&2; exit 1; }
    for f in readme.txt tune.sid icon.png locked.c Docs.app empty; do
        getfattr -d -m - -e hex "$MNT/src/$f" > "$W/sb-xattr-$f.txt" 2>/dev/null || true
        python3 -I - "$W/sb-info-$f.txt" "$W/sb-xattr-$f.txt" <<'PY'
import sys
info, xattr = open(sys.argv[1]).read().splitlines(), open(sys.argv[2]).read().splitlines()
want, item = {}, None
for line in info:
    key, _, val = line.partition(" ")
    val = val.strip()
    if key in ("type", "creator") and val != "none":
        want["user.oofs." + key] = val.strip("'").encode().hex()
    elif key == "flags" and val != "none":
        want["user.oofs.flags"] = val.encode().hex()
    elif key == "finder" and val != "none":
        want["user.oofs.finder"] = val
    elif key in ("created", "backup") and val != "none":
        want["user.oofs." + ("crtime" if key == "created" else "backup")] = val.encode().hex()
    elif key == "item":
        item = "user.oofs.a." + val[1:5].rstrip(" ")
        want[item] = ""
    elif line.startswith("          ") and item:
        want[item] = val
have = {}
for line in xattr:
    if line.startswith("user."):
        name, _, val = line.partition("=")
        have[name] = val[2:] if val.startswith("0x") else ""
if want != have:
    print("FAIL: %s: oofs info %s, the xattrs %s" % (sys.argv[1], sorted(want.items()), sorted(have.items())))
    sys.exit(1)
PY
    done
    n=$(grep -c '^user\.oofs' "$W/sa.txt")
    echo "   packed and unpacked: $n attributes the same (ARCHIVED too), the bytes the same, and oofs info agrees"
    umnt "$W/sb.oofs"
    clean "$W/sb.oofs" "single"
    elapsed "$t0"
    ;;
esac
done

printf '\nfuse-tests.sh: all passed\n'
