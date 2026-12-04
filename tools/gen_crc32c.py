#!/usr/bin/env python3
"""Generate, or check, lib/bytes.c's table of CRC-32C a byte at a time.

    python3 -I tools/gen_crc32c.py            print the table, as C, for lib/bytes.c
    python3 -I tools/gen_crc32c.py --check    check lib/bytes.c's table against it (exit status 1 if it differs)

CRC-32C (Castagnoli), reflected: entry i is the register after eight shifts of i, each shift XORing in the
polynomial 0x82F63B78 when the bit shifted out is 1. Standard library only.
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
POLY = 0x82F63B78
BEGIN = "static const uint32_t crcc_table[256] = {"


def table():
    out = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ POLY if c & 1 else c >> 1
        out.append(c)
    return out


def as_c(t):
    rows = [", ".join("0x%08XUL" % v for v in t[r:r + 8]) for r in range(0, 256, 8)]
    return BEGIN + "\n" + ",\n".join("    " + r for r in rows) + "\n};"


def main():
    if sys.argv[1:] == ["--check"]:
        path = os.path.join(ROOT, "lib", "bytes.c")
        with open(path) as f:
            src = f.read()
        if as_c(table()) not in src:
            m = re.search(re.escape(BEGIN) + r"(.*?)\};", src, re.S)
            got = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{8})UL", m.group(1))] if m else []
            bad = [i for i, v in enumerate(table()) if i >= len(got) or got[i] != v]
            print("gen_crc32c: lib/bytes.c's crcc_table differs from the generator's (%d entries read; first wrong: %s)"
                  % (len(got), bad[0] if bad else "layout"))
            return 1
        print("gen_crc32c: lib/bytes.c's crcc_table is the generator's")
        return 0
    if sys.argv[1:]:
        print(__doc__.strip())
        return 2
    print(as_c(table()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
