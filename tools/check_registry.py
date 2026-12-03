#!/usr/bin/env python3
"""Check OOFS's registry (spec/registry.txt) against spec/registry.md's rules.

    python3 -I tools/check_registry.py [spec/registry.txt]

Fails (exit status 1, each broken rule named) unless every code is valid, every code is unique within its kind,
every registered code holds an upper-case letter, every type has exactly one class and that class is
registered, and every extension is unique and maps to a registered type. Standard library only.
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QUOTED = re.compile(r"'([^']{4})'")
EXT = re.compile(r"^[A-Z0-9]{1,8}$")

failures = []


def fail(line_no, msg):
    failures.append("line %d: %s" % (line_no, msg))


def code_problem(code):
    """Why a code isn't valid as registry.md says, or None."""
    if len(code) != 4:
        return "not four characters"
    if any(not (0x20 <= ord(ch) <= 0x7E) for ch in code):
        return "a character outside printable ASCII"
    if code[0] == " ":
        return "starts with a space"
    if " " in code.rstrip(" "):
        return "a space before its end"
    if not any("A" <= ch <= "Z" for ch in code):
        return "no upper-case letter: all-lower-case codes are private and never registered"
    return None


def take_code(rest, line_no, what):
    m = QUOTED.match(rest)
    if not m:
        fail(line_no, "%s: no quoted four-character code in %r" % (what, rest))
        return None, rest
    code = m.group(1)
    why = code_problem(code)
    if why:
        fail(line_no, "%s %r: %s" % (what, code, why))
    return code, rest[m.end():].strip()


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "spec", "registry.txt")
    with open(path, encoding="ascii") as f:
        lines = f.read().splitlines()

    seen = {"class": {}, "type": {}, "creator": {}, "ext": {}}
    type_class = {}
    exts = []

    for n, raw in enumerate(lines, 1):
        line = raw.split("#", 1)[0].rstrip() if not raw.lstrip().startswith("#") else ""
        if not line.strip():
            continue
        kind, _, rest = line.strip().partition(" ")
        rest = rest.strip()
        if kind not in seen:
            fail(n, "unknown kind %r" % kind)
            continue
        if kind == "ext":
            name, _, rest = rest.partition(" ")
            if not EXT.match(name):
                fail(n, "extension %r: not 1-8 upper-case letters or digits" % name)
            tcode, rest = take_code(rest.strip(), n, "extension %s's type" % name)
            if name in seen["ext"]:
                fail(n, "extension %s given twice (first at line %d)" % (name, seen["ext"][name]))
            seen["ext"][name] = n
            exts.append((n, name, tcode))
            continue
        code, rest = take_code(rest, n, kind)
        if code is None:
            continue
        if code in seen[kind]:
            fail(n, "%s %r registered twice (first at line %d)" % (kind, code, seen[kind][code]))
        seen[kind][code] = n
        if kind == "type":
            m = QUOTED.match(rest)
            if not m:
                rest_desc = rest  # reported below, with every type that has no class
            else:
                type_class[code] = (n, m.group(1))
                rest_desc = rest[m.end():].strip()
                if QUOTED.match(rest_desc):
                    fail(n, "type %r has more than one class" % code)
        else:
            rest_desc = rest
        if not rest_desc:
            fail(n, "%s %r has no description" % (kind, code))

    for code, (n, cls) in type_class.items():
        if cls not in seen["class"]:
            fail(n, "type %r's class %r is not registered" % (code, cls))
    for code, n in seen["type"].items():
        if code not in type_class:
            fail(n, "type %r has no class" % code)
    for n, name, tcode in exts:
        if tcode is not None and tcode not in seen["type"]:
            fail(n, "extension %s maps to %r, not a registered type" % (name, tcode))
    for need in ("class", "type", "creator", "ext"):
        if not seen[need]:
            failures.append("no %s entries at all" % need)

    if failures:
        for msg in failures:
            print("check_registry: FAIL: " + msg, file=sys.stderr)
        print("check_registry: %d failures" % len(failures), file=sys.stderr)
        return 1
    print("check_registry: ok (%d classes, %d types, %d creators, %d extensions)"
          % (len(seen["class"]), len(seen["type"]), len(seen["creator"]), len(seen["ext"])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
