#!/bin/sh
# fuse-tests.sh: oofs-fuse's tests, run INSIDE tools/docker's container by tools/fuse-check.sh (not on the host:
# it mounts file systems as root). The source is in /src; each part makes its own volume and ends with fsck.oofs
# clean.
#
#   smoke      tests/test_fuse.py on both builds (rel, and san: address and undefined sanitizers)
#   pjdfstest  POSIX conformance, against tests/pjdfstest-expected.txt's expected failures
#   fsx        random reads, writes and truncates against a copy in memory (--long: at length)
#   workloads  git clone of this repository from a bundle, building it on the volume and running its tests;
#              unpacking cc65's source tarball and comparing it; building cc65 on the volume
set -eu
long=0
parts=""
for a in "$@"; do
    case "$a" in
    --long) long=1 ;;
    smoke|pjdfstest|fsx|workloads) parts="$parts $a" ;;
    *) echo "fuse-tests.sh: unknown argument $a" >&2; exit 16 ;;
    esac
done
[ -n "$parts" ] || parts="smoke pjdfstest fsx workloads"

cd /src
R=/src/build/rel
W=/work
MNT=$W/mnt
mkdir -p "$W" "$MNT"
mounted=""

cleanup() {
    if [ -n "$mounted" ]; then
        fusermount3 -u "$mounted" 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

step() { printf '\n== %s\n' "$*"; }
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

step "build: liboofs, the tools and oofs-fuse (rel; san for the smoke test)"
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

fsx)
    step "fsx: reads, writes, truncates, mapped reads and writes, against a copy in memory (-N $([ "$long" = 1 ] && echo 1000000 || echo 20000))"
    t0=$(date +%s)
    vol "$W/fsx.oofs" 256M
    mnt "$W/fsx.oofs"
    # no fallocate, hole punching, zero, collapse or insert range, clone, dedupe, copy or exchange range: the
    # driver has none of them (fsx would see EOPNOTSUPP)
    nofeat="-F -H -z -C -I -J -B -E -0"
    if [ "$long" = 1 ]; then
        n=1000000
        big=16777216
    else
        n=20000
        big=4194304
    fi
    for seed in 1 2; do
        fsx -q $nofeat -N "$n" -S "$seed" -l 1048576 -P "$W" "$MNT/fsx-small-$seed"
    done
    fsx -q $nofeat -N "$n" -S 3 -l "$big" -o 262144 -P "$W" "$MNT/fsx-big"
    # through the page cache, flushed and invalidated after each operation; and with O_DIRECT, past it, so
    # that every read is the driver's (fsx's close-and-reopen, -c, needs drop_caches, which a container can't)
    fsx -q $nofeat -N "$n" -S 4 -f -l 1048576 -P "$W" "$MNT/fsx-flush"
    fsx -q $nofeat -N "$n" -S 5 -Z -R -W -r 4096 -w 4096 -t 4096 -l "$big" -P "$W" "$MNT/fsx-direct"
    umnt "$W/fsx.oofs"
    clean "$W/fsx.oofs" fsx
    elapsed "$t0"
    ;;

workloads)
    step "workloads: git clone, build and test oofs on the volume; untar cc65 and compare; build cc65"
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
    make -C "$MNT/oofs" --no-print-directory -s -j"$(nproc)" VARIANT=rel bins
    (cd "$MNT/oofs" && build/rel/unit >/dev/null && build/rel/btree >/dev/null && build/rel/files >/dev/null)
    echo "   oofs built on the volume, and its unit tests passed there"
    umnt "$W/work.oofs"
    clean "$W/work.oofs" "building oofs"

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
    t1=$(date +%s)
    make -C "$MNT/cc65" -s -j"$(nproc)" >"$W/cc65-build.log" 2>&1 || { tail -40 "$W/cc65-build.log"; exit 1; }
    "$MNT/cc65/bin/cc65" --version
    printf 'int main(void) { return 0; }\n' > "$MNT/t.c"
    "$MNT/cc65/bin/cl65" -t c64 -o "$MNT/t.prg" "$MNT/t.c"
    echo "   cc65 built on the volume in $(( $(date +%s) - t1 ))s ($(find "$MNT/cc65" -type f | wc -l) files), and it compiles"
    umnt "$W/work.oofs"
    clean "$W/work.oofs" "building cc65"
    elapsed "$t0"
    ;;
esac
done

printf '\nfuse-tests.sh: all passed\n'
