#!/usr/bin/env python3
"""Check OOFS's registry (spec/registry.txt) against spec/registry.md's rules, and write or check the C tables taken
from it: the library's extension table (include/oofs_registry.h) and the tools' classes, types and creators
(include/oofs_registry_codes.h, F7: the bundle check and settype's warning).

    python3 -I tools/check_registry.py              check the registry, registry.md's tables and both headers
    python3 -I tools/check_registry.py FILE         check another registry file's rules alone
    python3 -I tools/check_registry.py --write      write both headers from spec/registry.txt

Fails (exit status 1, each broken rule named) unless every code is valid, every code is unique within its kind,
every registered code holds an upper-case letter, every type has exactly one class and that class is registered,
and every extension is unique and maps to a registered type (and to a registered creator, where it names one).
Without FILE it also fails unless spec/registry.md's seed (its classes, its type table with each type's class, its
creators and its extensions) and its class table say what registry.txt says, and unless include/oofs_registry.h is
what --write would write, and the same of include/oofs_registry_codes.h. Standard library only.
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QUOTED = re.compile(r"'([^']{4})'")
EXT = re.compile(r"^[A-Z0-9]{1,8}$")
HEADER = os.path.join(ROOT, "include", "oofs_registry.h")
CODES = os.path.join(ROOT, "include", "oofs_registry_codes.h")
DOC = os.path.join(ROOT, "spec", "registry.md")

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


def parse(path):
    """The registry: {kind: {code: line}}, {type: class}, [(line, ext, type, creator or None)]."""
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
            ccode = None
            if tcode is not None and rest:
                ccode, rest = take_code(rest, n, "extension %s's creator" % name)
                if ccode is not None and rest:
                    fail(n, "extension %s: more than a type and a creator" % name)
            if name in seen["ext"]:
                fail(n, "extension %s given twice (first at line %d)" % (name, seen["ext"][name]))
            seen["ext"][name] = n
            exts.append((n, name, tcode, ccode))
            continue
        code, rest = take_code(rest, n, kind)
        if code is None:
            continue
        if code in seen[kind]:
            fail(n, "%s %r registered twice (first at line %d)" % (kind, code, seen[kind][code]))
        seen[kind][code] = n
        rest_desc = rest
        if kind == "type":
            m = QUOTED.match(rest)
            if m:
                type_class[code] = (n, m.group(1))
                rest_desc = rest[m.end():].strip()
                if QUOTED.match(rest_desc):
                    fail(n, "type %r has more than one class" % code)
        if not rest_desc:
            fail(n, "%s %r has no description" % (kind, code))

    for code, (n, cls) in type_class.items():
        if cls not in seen["class"]:
            fail(n, "type %r's class %r is not registered" % (code, cls))
    for code, n in seen["type"].items():
        if code not in type_class:
            fail(n, "type %r has no class" % code)
    for n, name, tcode, ccode in exts:
        if tcode is not None and tcode not in seen["type"]:
            fail(n, "extension %s maps to %r, not a registered type" % (name, tcode))
        if ccode is not None and ccode not in seen["creator"]:
            fail(n, "extension %s names %r, not a registered creator" % (name, ccode))
    for need in ("class", "type", "creator", "ext"):
        if not seen[need]:
            failures.append("no %s entries at all" % need)
    return seen, {t: c for t, (_, c) in type_class.items()}, exts


# --- registry.md against registry.txt ---------------------------------------------------------------------------

def doc_section(text, start, end):
    i = text.find(start)
    j = text.find(end, i + len(start)) if i >= 0 else -1
    if i < 0 or j < 0:
        failures.append("registry.md: no section from %r to %r" % (start, end))
        return ""
    return text[i:j]


def check_doc(seen, type_class, exts):
    with open(DOC, encoding="utf-8") as f:
        text = f.read()
    seed = doc_section(text, "## The seed", "## The class table")
    classes = re.findall(r"`([^`]{4})`", doc_section(seed, "**Classes**", "**Types:**").split(":", 1)[-1])
    if sorted(classes) != sorted(seen["class"]):
        failures.append("registry.md: the seed's classes %s, not registry.txt's %s"
                        % (sorted(classes), sorted(seen["class"])))
    rows = re.findall(r"^\| `([^`]{4})` \| `([^`]{4})` \|", doc_section(seed, "**Types:**", "**Creators:**"), re.M)
    if dict(rows) != type_class or len(rows) != len(type_class):
        failures.append("registry.md: the type table (each type and its class) isn't registry.txt's")
    creators = re.findall(r"`([^`]{4})` [A-Z]", doc_section(seed, "**Creators:**", "**Extensions:**"))
    if sorted(creators) != sorted(seen["creator"]):
        failures.append("registry.md: the seed's creators %s, not registry.txt's" % sorted(creators))
    doc_exts = {}
    for part in " ".join(doc_section(seed, "**Extensions:**", "An extension is").split()).split(";"):
        names, sep, target = part.partition(" to ")
        if not sep:
            continue
        t = re.findall(r"`([^`]{4})`", target)
        for name in re.findall(r"`([A-Z0-9]{1,8})`", names):
            doc_exts[name] = t[0] if t else None
    want = {name: tcode for _, name, tcode, _ in exts}
    if doc_exts != want:
        failures.append("registry.md: the seed's extensions aren't registry.txt's (%s)"
                        % sorted(set(doc_exts.items()) ^ set(want.items())))
    table = doc_section(text, "## The class table", "## What the check proves")
    rows = re.findall(r"^\| `([^`]{4})` \|", table, re.M)
    if sorted(rows) != sorted(seen["class"]):
        failures.append("registry.md: the class table's classes aren't registry.txt's, each once")


# --- the C table ------------------------------------------------------------------------------------------------

def c_bytes(s, n):
    b = s.encode("ascii") + bytes(n - len(s))
    return ", ".join("0" if c == 0 else "'\\''" if c == 0x27 else "'\\\\'" if c == 0x5C else "'%s'" % chr(c)
                     for c in b)


def header_text(exts):
    out = ["/* oofs_registry.h: the registry's extension table, for liboofs's types by extension (lib/types.c).",
           " *",
           " * GENERATED by tools/check_registry.py --write from spec/registry.txt; do not edit. The rules are",
           " * spec/registry.md's. An entry: the extension (8 bytes, upper case, 0-padded), the type it gives (4) and",
           " * the creator (4; four 0 bytes for none). Included by lib/types.c alone.",
           " */",
           "#ifndef OOFS_REGISTRY_H",
           "#define OOFS_REGISTRY_H",
           "",
           "#include <stdint.h>",
           "",
           "#define OOFS_REG_EXTS %d" % len(exts),
           "",
           "static const uint8_t oofs_reg_ext[OOFS_REG_EXTS][16] = {"]
    for _, name, tcode, ccode in exts:
        out.append("    { %s,  %s,  %s }," % (c_bytes(name, 8), c_bytes(tcode, 4),
                                             c_bytes(ccode, 4) if ccode else "0, 0, 0, 0"))
    out += ["};", "", "#endif", ""]
    return "\n".join(out)


def codes_text(seen, type_class):
    out = ["/* oofs_registry_codes.h: the registry's classes, types (each with its class) and creators, for the tools'",
           " * checks: a manifest's codes in the bundle check, and settype's warning (cmd/bundle.c, F7).",
           " *",
           " * GENERATED by tools/check_registry.py --write from spec/registry.txt; do not edit. The rules are",
           " * spec/registry.md's. A type's entry is its code (4 bytes) and its class's (4). Not the library's: a file",
           " * system has no use for a class (format.md, point 18). Included by cmd/bundle.c alone.",
           " */",
           "#ifndef OOFS_REGISTRY_CODES_H",
           "#define OOFS_REGISTRY_CODES_H",
           "",
           "#include <stdint.h>",
           "",
           "#define OOFS_REG_CLASSES %d" % len(seen["class"]),
           "#define OOFS_REG_TYPES %d" % len(seen["type"]),
           "#define OOFS_REG_CREATORS %d" % len(seen["creator"]),
           "",
           "static const uint8_t oofs_reg_class[OOFS_REG_CLASSES][4] = {"]
    out += ["    { %s }," % c_bytes(c, 4) for c in seen["class"]]
    out += ["};", "", "static const uint8_t oofs_reg_type[OOFS_REG_TYPES][8] = {"]
    out += ["    { %s,  %s }," % (c_bytes(t, 4), c_bytes(type_class[t], 4)) for t in seen["type"]]
    out += ["};", "", "static const uint8_t oofs_reg_creator[OOFS_REG_CREATORS][4] = {"]
    out += ["    { %s }," % c_bytes(c, 4) for c in seen["creator"]]
    out += ["};", "", "#endif", ""]
    return "\n".join(out)


def main():
    args = sys.argv[1:]
    write = "--write" in args
    args = [a for a in args if a != "--write"]
    path = args[0] if args else os.path.join(ROOT, "spec", "registry.txt")
    seen, type_class, exts = parse(path)
    if write and not failures:
        with open(HEADER, "w", encoding="ascii") as f:
            f.write(header_text(exts))
        with open(CODES, "w", encoding="ascii") as f:
            f.write(codes_text(seen, type_class))
        print("check_registry: wrote %s (%d extensions) and %s (%d classes, %d types, %d creators)"
              % (os.path.relpath(HEADER, ROOT), len(exts), os.path.relpath(CODES, ROOT), len(seen["class"]),
                 len(seen["type"]), len(seen["creator"])))
        return 0
    if not args and not write:
        check_doc(seen, type_class, exts)
        try:
            with open(HEADER, encoding="ascii") as f:
                have = f.read()
        except OSError:
            have = None
        if not failures and have != header_text(exts):
            failures.append("include/oofs_registry.h isn't the registry's: run tools/check_registry.py --write")
        try:
            with open(CODES, encoding="ascii") as f:
                have = f.read()
        except OSError:
            have = None
        if not failures and have != codes_text(seen, type_class):
            failures.append("include/oofs_registry_codes.h isn't the registry's: run tools/check_registry.py --write")

    if failures:
        for msg in failures:
            print("check_registry: FAIL: " + msg, file=sys.stderr)
        print("check_registry: %d failures" % len(failures), file=sys.stderr)
        return 1
    print("check_registry: ok (%d classes, %d types, %d creators, %d extensions%s)"
          % (len(seen["class"]), len(seen["type"]), len(seen["creator"]), len(seen["ext"]),
             "; registry.md's tables and both headers agree" if not args else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
