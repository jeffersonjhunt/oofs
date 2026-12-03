#!/usr/bin/env python3
"""pjdfstest's results against the expected failures: every test that failed must be listed in the expected
file with the reason it fails on OOFS, and every listed test must still fail (so that the list stays exact).

    python3 -I tests/pjdfstest_check.py OUTDIR tests/pjdfstest-expected.txt

OUTDIR holds one `prove -v` output a test file, named after its path with '/' as '--' (chmod--00.t.tap). The
expected file has a line a group of failures: a test file's path (a shell glob: link/*.t), the test numbers
(1,3,5-9, or * for all; ?7 or ?7-9 for a test that may pass or fail, such as a date compared across a one-second
sleep at two-second steps; ?bare for every test that fails with no description, which in pjdfstest is a
test_check, in the files listed with it a comparison of two dates), and after '#', the reason.
"""

import fnmatch
import os
import re
import sys


def parse_numbers(spec):
    """(must fail, may fail): '*' is every test, may fail; a number or range with '?' before it may pass too."""
    if spec == "*":
        return None, None
    must, may = set(), set()
    for part in spec.split(","):
        if part == "?bare":
            may.add("bare")
            continue
        dest = must
        if part.startswith("?"):
            dest = may
            part = part[1:]
        if "-" in part:
            a, b = part.split("-")
            dest.update(range(int(a), int(b) + 1))
        else:
            dest.add(int(part))
    return must, may


def ranges(nums):
    nums = sorted(nums)
    out = []
    i = 0
    while i < len(nums):
        j = i
        while j + 1 < len(nums) and nums[j + 1] == nums[j] + 1:
            j += 1
        out.append(str(nums[i]) if i == j else "%d-%d" % (nums[i], nums[j]))
        i = j + 1
    return ",".join(out)


def load_expected(path):
    rules = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            body, _, reason = line.partition("#")
            body = body.strip()
            if not body:
                continue
            fields = body.split()
            if len(fields) != 2 or not reason.strip():
                sys.exit("%s: a line needs a file, the tests and a reason: %r" % (path, line))
            must, may = parse_numbers(fields[1])
            rules.append((fields[0], must, may, reason.strip()))
    return rules


def results(path):
    """(planned, {number: passed}, {number: the failing line}) from a prove -v output."""
    plan = 0
    got = {}
    lines = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = re.match(r"^(not )?ok (\d+)", line)
            if m:
                # a TODO or SKIP directive counts as passed, as prove counts it
                ok = m.group(1) is None or bool(re.search(r"#\s*(TODO|SKIP)", line, re.I))
                got[int(m.group(2))] = ok
                if not ok:
                    lines[int(m.group(2))] = line.strip()
                continue
            m = re.match(r"^1\.\.(\d+)", line)
            if m:
                plan = int(m.group(1))
    return plan, got, lines


def main():
    outdir, expected_path = sys.argv[1], sys.argv[2]
    rules = load_expected(expected_path)
    total = passed = 0
    expected_fail = 0
    unexpected = []
    fixed = []
    used = set()
    for name in sorted(os.listdir(outdir)):
        if not name.endswith(".tap"):
            continue
        test = name[:-4].replace("--", "/")
        plan, got, lines = results(os.path.join(outdir, name))
        failed = {n for n, ok in got.items() if not ok}
        missing = {n for n in range(1, plan + 1) if n not in got}
        if plan == 0:
            missing = {0}                       # no plan: the script didn't run
        total += max(plan, len(got))
        passed += sum(1 for ok in got.values() if ok)
        bad = failed | missing
        allowed = set()
        must = set()
        for i, (pat, m_nums, may_nums, reason) in enumerate(rules):
            if fnmatch.fnmatch(test, pat):
                used.add(i)
                if m_nums is None:
                    allowed = None
                    break
                if "bare" in may_nums:
                    allowed |= {n for n in failed if n not in lines or re.match(r"^not ok \d+\s*$", lines[n])}
                allowed |= m_nums | {n for n in may_nums if n != "bare"}
                must |= m_nums
        if allowed is None:
            expected_fail += len(bad)
            continue
        expected_fail += len(bad & allowed)
        if bad - allowed:
            unexpected.append("%s: %s" % (test, ranges(bad - allowed) if bad - allowed != {0} else "did not run"))
            for n in sorted(bad - allowed):
                if n in lines:
                    unexpected.append("    " + lines[n])
        if must - bad:
            fixed.append("%s: %s now pass" % (test, ranges(must - bad)))
    for i, rule in enumerate(rules):
        pat = rule[0]
        if i not in used:
            fixed.append("%s: matches no test file" % pat)
    print("pjdfstest: %d tests, %d passed, %d expected failures, %d unexpected failures, %d listed that pass"
          % (total, passed, expected_fail, sum(1 for u in unexpected if not u.startswith(" ")), len(fixed)))
    for u in unexpected:
        print(u if u.startswith(" ") else "UNEXPECTED FAILURE: " + u)
    for f in fixed:
        print("LISTED BUT PASSING:", f)
    return 1 if unexpected or fixed else 0


if __name__ == "__main__":
    sys.exit(main())
