#!/usr/bin/env python3
"""Check OOFS's fold and order tables against spec/order.md's rules.

    python3 -I tools/check_order.py [--order spec/order.bin] [--fold spec/fold.bin]
                                    [--header include/oofs_order.h]

It reads the generated data, not the generator, and states each rule again on its own terms: the fold
against Python's own Latin-1 lower case, the order against the examples and the placements order.md
gives. Any failure is printed and the exit status is 1. Standard library only.
"""

import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The controls, "/", ":", and the no-break space and soft hyphen (refused as look-alikes, the owner, 2026-12-03).
EXCLUDED = set(range(0x00, 0x20)) | set(range(0x7F, 0xA0)) | {ord("/"), ord(":"), 0xA0, 0xAD}
CAPITAL_FIRST = 131
EXCLUDED_FIRST = 187

failures = []


def fail(msg):
    failures.append(msg)


def expect(cond, msg):
    if not cond:
        fail(msg)
    return cond


def show(c):
    return "%02X (%r)" % (c, chr(c))


def read_bin(path):
    with open(path, "rb") as f:
        data = f.read()
    if not expect(len(data) == 256, "%s: %d bytes, not 256" % (path, len(data))):
        data = (data + bytes(256))[:256]
    return list(data)


def read_header(path):
    """The four arrays of oofs_order.h, and its two place constants."""
    with open(path, encoding="ascii") as f:
        text = f.read()
    arrays = {}
    for name in ("oofs_fold", "oofs_order", "oofs_unorder", "oofs_upper"):
        m = re.search(r"\b%s\[256\]\s*#ifdef OOFS_ORDER_DEFINE\s*=\s*\{(.*?)\}" % name, text, re.S)
        if not expect(m is not None, "%s: no array %s" % (path, name)):
            continue
        body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
        values = [int(v, 0) for v in body.replace("\n", " ").split(",") if v.strip()]
        expect(len(values) == 256, "%s: %s has %d entries" % (path, name, len(values)))
        arrays[name] = values
    consts = {}
    for name in ("OOFS_PLACE_CAPITAL_FIRST", "OOFS_PLACE_EXCLUDED_FIRST"):
        m = re.search(r"#define\s+%s\s+(\d+)" % name, text)
        if expect(m is not None, "%s: no %s" % (path, name)):
            consts[name] = int(m.group(1))
    return arrays, consts


def unicode_lower(c):
    low = chr(c).lower()
    return ord(low) if len(low) == 1 and ord(low) < 256 else c


def check_fold(fold):
    capitals = {c for c in range(256) if c not in EXCLUDED and unicode_lower(c) != c}
    expect(capitals == set(range(0x41, 0x5B)) | (set(range(0xC0, 0xDF)) - {0xD7}),
           "the capitals by Unicode are not A-Z and C0-DE less D7")
    for c in range(256):
        want = unicode_lower(c) if c not in EXCLUDED else c
        expect(fold[c] == want, "fold[%s] = %02X, wants %02X" % (show(c), fold[c], want))
        expect(fold[fold[c]] == fold[c], "fold is not idempotent at %s" % show(c))
    # One to one: no two capitals fold to one small letter, and none folds onto another capital.
    images = [fold[c] for c in capitals]
    expect(len(set(images)) == len(images), "two capitals fold to one letter")
    expect(not (set(images) & capitals), "a capital folds to a capital")
    # The letters with no capital in Latin-1 fold to themselves.
    for c in (0xDF, 0xFF, 0xB5):
        expect(fold[c] == c, "%s folds, and has no Latin-1 capital" % show(c))
    return capitals


def check_order(order, capitals, fold):
    expect(sorted(order) == list(range(256)), "order is not a permutation of 0-255")
    unorder = [0] * 256
    for c in range(256):
        unorder[order[c] & 0xFF] = c

    allowed = [c for c in range(256) if c not in EXCLUDED]
    folded = [c for c in allowed if c not in capitals]
    expect(len(folded) == CAPITAL_FIRST, "%d folded codes, not %d" % (len(folded), CAPITAL_FIRST))
    for c in range(256):
        p = order[c]
        if c in EXCLUDED:
            expect(p >= EXCLUDED_FIRST, "excluded code %s has place %d, below %d"
                   % (show(c), p, EXCLUDED_FIRST))
        elif c in capitals:
            expect(CAPITAL_FIRST <= p < EXCLUDED_FIRST, "capital %s has place %d, outside %d-%d"
                   % (show(c), p, CAPITAL_FIRST, EXCLUDED_FIRST - 1))
            expect(p - CAPITAL_FIRST == sorted(capitals, key=lambda k: order[fold[k]]).index(c),
                   "capital %s is not in its small letter's order" % show(c))
        else:
            expect(p < CAPITAL_FIRST, "folded code %s has place %d, not below %d"
                   % (show(c), p, CAPITAL_FIRST))
    expect(sorted(EXCLUDED, key=lambda c: order[c]) == sorted(EXCLUDED),
           "the excluded codes are not in code order")
    return unorder


def key(name, order, fold):
    return bytes(order[fold[ord(ch)]] for ch in name)


def check_examples(order, fold):
    def in_order(seq, why):
        keys = [key(s, order, fold) for s in seq]
        ok = all(a < b for a, b in zip(keys, keys[1:]))
        expect(ok, "%s: %s does not sort in that order" % (why, " < ".join(seq)))

    in_order(["a", "à", "á", "â", "ã", "ä", "å", "b", "c", "ç"], "the design's example")
    in_order(["École", "Zebra"], "the design's example")
    in_order(["a", "à", "b"], "the brief's example")
    in_order(["file10", "file2"], "digits sort as characters")
    in_order(["abc", "abcd"], "a prefix sorts first")
    expect(key("École", order, fold) == key("école", order, fold) == key("ÉCOLE", order, fold),
           "École, école and ÉCOLE do not share one key")
    expect(key("ZEBRA", order, fold) == key("zebra", order, fold), "ZEBRA and zebra differ")

    # The placements order.md states, one by one.
    for c in (0xA0, 0xAD):
        expect(order[c] >= EXCLUDED_FIRST, "%s is not excluded (refused as a look-alike)" % show(c))
    expect(len(EXCLUDED) == 69 and 256 - EXCLUDED_FIRST == 69, "not 69 excluded codes")
    in_order([" ", "!", "~", "\u00a1", "\u00bf", "\u00d7", "\u00f7", "0"],
             "spaces, then ASCII symbols, then Latin-1 symbols, then digits")
    in_order(["0", "1", "¹", "2", "²", "3", "³", "4", "9", "a"],
             "superscripts after their digits, digits before letters")
    in_order(["å", "æ", "b"], "æ after a's accents")
    in_order(["d", "ð", "e"], "ð after d")
    in_order(["ö", "ø", "p"], "ø after o's accents")
    in_order(["s", "ß", "t"], "ß after s")
    in_order(["y", "ý", "ÿ", "z", "þ"], "ý ÿ after y, þ after z")
    in_order(["ª", "µ", "º", "0"], "ª µ º with the symbols")
    every_letter = [chr(c) for c in range(0x61, 0x7B)]
    in_order(every_letter, "a-z in order")
    # þ is the last letter: nothing allowed folds above it.
    top = max(order[fold[c]] for c in range(256) if c not in EXCLUDED)
    expect(top == order[0xFE] == CAPITAL_FIRST - 1, "þ is not the last folded place")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--order", default=os.path.join(ROOT, "spec", "order.bin"))
    ap.add_argument("--fold", default=os.path.join(ROOT, "spec", "fold.bin"))
    ap.add_argument("--header", default=os.path.join(ROOT, "include", "oofs_order.h"))
    args = ap.parse_args()

    order = read_bin(args.order)
    fold = read_bin(args.fold)
    capitals = check_fold(fold)
    unorder = check_order(order, capitals, fold)
    check_examples(order, fold)

    arrays, consts = read_header(args.header)
    upper = list(range(256))
    for c in capitals:
        upper[fold[c]] = c
    for name, want in (("oofs_fold", fold), ("oofs_order", order),
                       ("oofs_unorder", unorder), ("oofs_upper", upper)):
        if name in arrays:
            expect(arrays[name] == want, "%s: %s differs from the tables" % (args.header, name))
    expect(consts.get("OOFS_PLACE_CAPITAL_FIRST") == CAPITAL_FIRST, "header: wrong capital boundary")
    expect(consts.get("OOFS_PLACE_EXCLUDED_FIRST") == EXCLUDED_FIRST, "header: wrong excluded boundary")

    if failures:
        for msg in failures[:40]:
            print("check_order: FAIL: " + msg, file=sys.stderr)
        if len(failures) > 40:
            print("check_order: ... and %d more" % (len(failures) - 40), file=sys.stderr)
        print("check_order: %d failures" % len(failures), file=sys.stderr)
        return 1
    print("check_order: ok (256 places; 131 folded, 56 capitals, 69 excluded; fold one to one; examples hold)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
