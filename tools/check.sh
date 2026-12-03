#!/bin/sh
# check.sh: the repository's one gate. It builds the library and tools twice (-Os, and with the address and
# undefined sanitizers), runs the unit tests and the tool tests on both builds, checks the order tables and the
# registry, and prints the library's object sizes. Any failure stops it with a non-zero status.
#
#   tools/check.sh
set -eu
cd "$(dirname "$0")/.."
start=$(date +%s)

step() { printf '\n== %s\n' "$*"; }

step "build (rel -Os, san -fsanitize=address,undefined)"
make --no-print-directory -s all

step "unit tests: the base (unit), the nodes, B-tree and catalog (btree)"
build/rel/unit
build/san/unit
build/rel/btree
build/san/btree

step "tool tests: mkfs.oofs, fsck.oofs, the golden image"
python3 -I tests/test_tools.py --bin build/rel
python3 -I tests/test_tools.py --bin build/san

step "order tables and registry"
python3 -I tools/check_order.py
python3 -I tools/check_registry.py

step "library object sizes (-Os, host gcc: a trend, not the 65C816's figure)"
size $(ls build/rel/lib/*.o | sort)

printf '\ncheck.sh: all passed in %ss\n' "$(( $(date +%s) - start ))"
