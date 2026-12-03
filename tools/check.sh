#!/bin/sh
# check.sh: the repository's one gate. It builds the library and tools twice (-Os, and with the address and
# undefined sanitizers), runs the unit tests and the tool tests on both builds, checks the order tables and the
# registry, and prints the library's object sizes. Any failure stops it with a non-zero status. It needs no Docker
# and no FUSE: oofs-fuse's tests, which need both, are tools/fuse-check.sh's (README.md, "The Docker route").
#
#   tools/check.sh            the gate: a quick model test and a short fuzz run
#   tools/check.sh --long     the same, then the model test at length and 10 minutes of fuzzing (sanitizer build)
set -eu
long=0
[ "${1:-}" = "--long" ] && long=1
cd "$(dirname "$0")/.."
start=$(date +%s)

step() { printf '\n== %s\n' "$*"; }

step "build (rel -Os, san -fsanitize=address,undefined)"
make --no-print-directory -s all

step "unit tests: the base (unit), the nodes, B-tree and catalog (btree), streams and files (files), metadata (meta), oofs-fuse's mapping (fmap)"
build/rel/unit
build/san/unit
build/rel/btree
build/san/btree
build/rel/files
build/san/files
build/rel/meta
build/san/meta
build/rel/fmap
build/san/fmap

step "model test (seeded: liboofs against a model in memory) and fuzzer (damaged images, sanitizer build)"
build/san/model -r 2 -n 3000
build/san/fuzz -i 3000

step "tool tests: mkfs.oofs, fsck.oofs, the golden images"
python3 -I tests/test_tools.py --bin build/rel
python3 -I tests/test_tools.py --bin build/san

step "order tables and registry"
python3 -I tools/check_order.py
python3 -I tools/check_registry.py

step "library object sizes (-Os, host gcc: a trend, not the 65C816's figure)"
size $(ls build/rel/lib/*.o | sort)

if [ "$long" = 1 ]; then
    step "long runs: the model test at length, then fuzzing for 10 minutes"
    build/rel/model -r 20 -n 40000 -s 1000
    build/san/fuzz -t 600 -s "$(date +%s)"
fi

printf '\ncheck.sh: all passed in %ss\n' "$(( $(date +%s) - start ))"
printf 'oofs-fuse through the kernel (Docker, /dev/fuse): tools/fuse-check.sh\n'
