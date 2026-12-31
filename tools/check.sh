#!/bin/sh
# check.sh: the repository's one gate. It builds the library and tools twice (-Os, and with the address and
# undefined sanitizers), runs the unit tests and the tool tests on both builds, checks the order tables, the
# registry and the CRC-32C table, checks the Actions gate's workflow and builder image file (tests/test_gate.py),
# and prints the library's object sizes. Any failure stops it with a non-zero status. Without `fuse` it needs no
# Docker and no FUSE: oofs-fuse's tests, which need both, are tools/fuse-check.sh's (README.md, "The Docker
# route").
#
#   tools/check.sh            the gate: a quick model test, a short fuzz run and a short power-cut run
#   tools/check.sh fuse       the same, then oofs-fuse's tests through the kernel: tools/fuse-check.sh (Docker and
#                             /dev/fuse: on the runner, the build host's; oofs issue 21)
#   tools/check.sh fuse PART  only those parts of it: smoke, pjdfstest, fsx, workloads, xattrs, single; and the
#                             release's parts, each a run of its own: cc65-lib1 and cc65-lib2 (the workloads
#                             with half of cc65's build on the volume each) and fsx at length,
#                             fsx-small1, fsx-small2, fsx-flush, fsx-big and fsx-direct (oofs issue 25)
#   tools/check.sh --long     the same, then the model test at length, the power-cut harness at length, and 10
#                             minutes of fuzzing (sanitizer build), from seed 1000; --seed=N fuzzes from N instead
#                             (oofs issue 29: a fixed seed, not the clock's), and the seed is printed either way
set -eu
long=0
seed=1000
seeded=0
fuse=0
parts=""
for word in "$@"; do
    case $word in
    --long) long=1 ;;
    --seed=*)
        seed=${word#--seed=}
        seeded=1
        case $seed in ''|*[!0-9]*) echo "usage: tools/check.sh: --seed=N needs a number" >&2; exit 2 ;; esac ;;
    fuse) fuse=1 ;;
    smoke|pjdfstest|fsx|workloads|xattrs|single|cc65-lib1|cc65-lib2|fsx-small1|fsx-small2|fsx-flush|fsx-big|fsx-direct) parts="$parts $word" ;;
    *) echo "usage: tools/check.sh [--long [--seed=N]] [fuse [PART ...]]" >&2; exit 2 ;;
    esac
done
if [ "$seeded" = 1 ] && [ "$long" = 0 ]; then
    echo "usage: tools/check.sh [--long [--seed=N]] [fuse [PART ...]]: --seed=N is the long fuzz's, so it needs --long" >&2
    exit 2
fi
if [ -n "$parts" ] && [ "$fuse" = 0 ]; then
    echo "usage: tools/check.sh [--long [--seed=N]] [fuse [PART ...]]: a part of the FUSE check needs fuse" >&2
    exit 2
fi
cd "$(dirname "$0")/.."
start=$(date +%s)

step() { printf '\n== %s\n' "$*"; }

step "build (rel -Os, san -fsanitize=address,undefined)"
make --no-print-directory -s all

step "unit tests: the base (unit), the nodes, B-tree and catalog (btree), streams and files (files), metadata (meta), the intent log (log), oofs-fuse's mapping (fmap), OO-Single, the manifest and the bundle check (single)"
build/rel/unit
build/san/unit
build/rel/btree
build/san/btree
build/rel/files
build/san/files
build/rel/meta
build/san/meta
build/rel/log
build/san/log
build/rel/fmap
build/san/fmap
build/rel/single
build/san/single

step "model test (seeded: liboofs against a model in memory) and fuzzer (damaged images and OO-Single files, sanitizer build)"
build/san/model -r 2 -n 3000
build/san/fuzz -i 3000

step "power cuts (seeded: every write of short runs cut, torn and reordered; the promise checked after each)"
build/rel/crash -r 8 -n 40
build/san/crash -r 1 -n 40

step "tool tests: mkfs.oofs, fsck.oofs, the golden images; oofs"
python3 -I tests/test_tools.py --bin build/rel
python3 -I tests/test_tools.py --bin build/san
python3 -I tests/test_oofs.py --bin build/rel
python3 -I tests/test_oofs.py --bin build/san

step "order tables, registry and the CRC-32C table"
python3 -I tools/check_order.py
python3 -I tools/check_registry.py
python3 -I tools/gen_crc32c.py --check

step "the gate's workflow and builder image: the sdlc gate scaffold's text, and nothing private (tests/test_gate.py)"
python3 -I tests/test_gate.py

step "library object sizes (-Os, host gcc: a trend, not the 65C816's figure)"
size $(ls build/rel/lib/*.o | sort)

if [ "$long" = 1 ]; then
    step "long runs: the model test at length, power cuts at length, then fuzzing for 10 minutes from seed $seed"
    build/rel/model -r 20 -n 40000 -s 1000
    build/rel/crash -r 40 -n 60 -s 1000
    build/rel/crash -r 20 -n 400 -c 400 -s 2000
    build/rel/crash -r 20 -n 60 -s 91357           # a shrink then a write past the end, reordered (F6)
    build/san/fuzz -t 600 -s "$seed"
fi

if [ "$fuse" = 1 ]; then
    step "oofs-fuse through the kernel: tools/fuse-check.sh (${parts# }$([ -n "$parts" ] || echo 'smoke, pjdfstest, fsx, workloads, xattrs, single'))"
    # $parts unquoted: the part names, each a word
    sh tools/fuse-check.sh $parts
fi

printf '\ncheck.sh: all passed in %ss\n' "$(( $(date +%s) - start ))"
[ "$fuse" = 1 ] || printf 'oofs-fuse through the kernel (Docker, /dev/fuse): tools/check.sh fuse\n'
