#!/usr/bin/env python3
"""This repository's gate on the fleet's Actions runner: the workflow, the builder Dockerfile and the runbook.

Written by the sdlc skill's `forge.py gate init`. Nothing here reaches a host, a Docker daemon, a registry or the
forge: the files are read as text.

What is held:
- the workflow is the sdlc gate scaffold's text at the version its first line names. Only this project's own
  values may differ: the default command (twice, one text), the builder Dockerfile's path, the image's name,
  this test's path, the image files (twice, one text), the gate job's time limit, and whether the gate job has
  the Docker socket. Each is held to what `gate init` takes for it. A step edited by hand fails here. The steps
  themselves are the forge repository's, tested there;
- the Dockerfile: its base by digest through one `ARG BASE=` line that the workflow's build reads, one FROM;
  nothing copied in or bind-mounted unless the workflow names image files (they are the build's whole context,
  and the image's tag covers them), each of which is a file here and no link; no mount but those and the three data
  secrets, which are never an ARG or an ENV;
- nothing private is named in the workflow, the Dockerfile or the runbook beside it.

    python3 -I <this file>        as a script: prints each failure, exit 1 when there is one
    pytest <this file>            the same checks

Standard library only. `forge.py gate init --check` compares this file with the installed scaffold too; the one
part it does not read is "this project's own", below.
"""

import hashlib
import json
import os
import re
import sys

SCAFFOLD = 4
# the SHA-256 of the scaffold's workflow at that version, with this project's own values taken out again
PINNED = "51c09e887fe83ece622348679094bf335f13ea35a7f429876da4ef5554871acf"

# ---- this project's own: `gate init --check` does not read between these two lines ----
# Dotted words the Dockerfile and the runbook say that are no host (a file, a library), and public URLs they may
# name. A new dotted word or URL fails test_nothing_private until someone has looked at it and put it here.
SAYABLE_HERE = {"fuse-check.sh", "agents.md"}
URLS_HERE = ()
# ---- end of this project's own ----

WORKFLOW = os.path.join(".gitea", "workflows", "gate.yaml")
VERSION_LINE = re.compile(r"# sdlc gate scaffold: (\d+)\n")
TOKENS = {"command": "@@COMMAND@@", "dockerfile": "@@DOCKERFILE@@", "name": "@@NAME@@", "test": "@@TEST@@",
          "image_files": "@@IMAGE_FILES@@", "timeout": "@@TIMEOUT@@", "docker": "@@DOCKER@@"}
TIMEOUT_DEFAULT, TIMEOUT_MOST = 90, 180        # minutes; the most is the runner's own limit for a job, 3 hours
SOCKET = "      volumes:\n        - /var/run/docker.sock:/var/run/docker.sock\n"
DATA_SECRETS = ("CI_DATA_KEY_ID", "CI_DATA_KEY", "GATE_DATA")

# This project's own values, each by the places the scaffold writes it: (which, a pattern whose second group is
# the value, how many times). Everything outside these places is the scaffold's text. The command's two places
# are read first and taken out, so a command may hold any text, the other values' included.
COMMAND_SLOTS = (
    (r'(the check to run, from the repository\'s root"\n        default: )("[^\n]*")(\n)', 1),
    (r'(\n  GATE_DEFAULT_CMD: )("[^\n]*")(\n)', 1),
)
SLOTS = (
    ("test", r"(\A# sdlc gate scaffold: \d+\n# sdlc gate test: )([^\n]*)(\n)", 1),
    ("dockerfile", r"(tag=\$\(sha256sum src/)(\S+)( \| cut -c1-64\)\n)", 1),
    ("dockerfile", r"(base=\$\(sed -n 's/\^ARG BASE=//p' )(\S+)(\)\n)", 1),
    ("dockerfile", r"( - < )(\S+)(\n)", 1),
    ("name", r"(/ci/)(\S+?)(-builder:)", 4),
    ("name", r"( ci/)(\S+?)(-builder:)", 3),
)
# The places only scaffolds 1 and 2 have, and those scaffold 3 added. An older workflow is read so that
# `gate init --check` can print the line that moves it; what it has no place for is the default.
SLOTS_BEFORE_3 = (
    ("dockerfile", r"(tag=\$\(sha256sum )(?!src/)(\S+)( \| cut -c1-64\)\n)", 1),
)
SLOTS_FROM_3 = (
    ("dockerfile", r'(docker build "\$@" -f )(\S+)( "\$cfg/context"\n)', 1),
    ("image_files", r'(\n          IMAGE_FILES: ")([^"\n]*)("\n)', 2),
    ("timeout", r"(This line is the gate job's time limit:\n    timeout-minutes: )([^\n]*)(\n)", 1),
    ("docker", r"(Without\n      # the two lines the job has no socket\.\n)((?:" + re.escape(SOCKET) + r")?)(      # Labels on )", 1),
)
OLDER = {"image_files": "", "timeout": str(TIMEOUT_DEFAULT), "docker": ""}
SAID = {"image_files": "image files", "timeout": "time limit", "docker": "Docker socket's lines"}


# What `forge.py gate init` takes for each value. A value read back from the workflow is held to the same: a
# path or a name is pasted into a shell script as it is, so one that init would refuse is a hand edit.
def bad_command(text):
    """Why TEXT cannot be the gate's default command, or None."""
    if not text.strip():
        return "it is empty"
    if text != text.strip():
        return "it starts or ends with a space (a dispatch that names it would not give the same text)"
    if not text.isprintable():
        return "it holds a line break, a control character or a character that does not print: one line of text"
    if "${{" in text:
        return "it holds `${{`: the runner would read it as an expression of its own"
    return None


def bad_path(text):
    """Why TEXT cannot be a file's path inside the repository, or None."""
    if not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9._-]*(/[A-Za-z0-9_][A-Za-z0-9._-]*)*", text) or ".." in text.split("/"):
        return "a path inside the repository is letters, digits, `.`, `_`, `-` and `/`, no part starting with `.` or `-`"
    return None


def bad_name(text):
    """Why TEXT cannot be the image's name, or None."""
    if not re.fullmatch(r"[a-z0-9]+(?:[._-][a-z0-9]+)*", text):
        return "an image's name is lower-case letters and digits, with single `.`, `_` or `-` between them"
    return None


def bad_image_files(text):
    """Why TEXT cannot be the image files as the workflow writes them (paths, sorted, one space between), or None."""
    files = text.split(" ") if text else []
    for f in files:
        if bad_path(f):
            return f"{f!r}: {bad_path(f)}"
    if files != sorted(set(files)):
        return "the image files are written sorted, each once, with one space between them"
    return None


def bad_timeout(text):
    """Why TEXT cannot be the gate job's time limit in minutes, or None."""
    if not re.fullmatch(r"[1-9][0-9]{0,2}", text) or int(text) > TIMEOUT_MOST:
        return (f"the gate job's time limit is whole minutes, 1 to {TIMEOUT_MOST}: the runner stops any job at "
                "3 hours, whatever the workflow says")
    return None


BAD = {"dockerfile": bad_path, "test": bad_path, "name": bad_name, "image_files": bad_image_files,
       "timeout": bad_timeout}


def taken_apart(text):
    """The workflow's TEXT as (this project's own values, the text with them taken out). The values: the command
    as the file writes it (a quoted scalar), the Dockerfile's path, the image's name, the test's path, the image
    files (paths with a space between, or ""), the gate job's minutes, and the Docker socket's two lines or "".
    ValueError when a place is missing, two places differ, or a value is one `gate init` would not write."""
    older = (version(text) or SCAFFOLD) < 3
    found = {}

    def take(which, pattern, times, text):
        values = [m.group(2) for m in re.finditer(pattern, text)]
        if len(values) != times:
            raise ValueError(f"the {SAID.get(which, which)} is written {len(values)} times in a place where the "
                             f"scaffold writes it {times}")
        found.setdefault(which, set()).update(values)
        return re.sub(pattern, lambda m: m.group(1) + TOKENS[which] + m.group(3), text)

    for pattern, times in COMMAND_SLOTS:
        text = take("command", pattern, times, text)
    for which, pattern, times in SLOTS + (SLOTS_BEFORE_3 if older else SLOTS_FROM_3):
        text = take(which, pattern, times, text)
    for which, values in found.items():
        if len(values) != 1:
            raise ValueError(f"the {SAID.get(which, which)} is not one text everywhere: {sorted(values)}")
    own = {which: values.pop() for which, values in found.items()}
    if older:
        own.update(OLDER)
    try:
        command = json.loads(own["command"])
        if not isinstance(command, str) or json.dumps(command, ensure_ascii=False) != own["command"]:
            raise ValueError("it is not the quoted text `gate init` writes")
    except ValueError as e:
        raise ValueError(f"the command {own['command']!r} is not one `gate init` would write: {e}") from None
    why = bad_command(command)
    if why:
        raise ValueError(f"the command {command!r} is not one `gate init` would write: {why}")
    for which, bad in BAD.items():
        if bad(own[which]):
            raise ValueError(f"the {SAID.get(which, which)} {own[which]!r} is not one `gate init` would write: "
                             f"{bad(own[which])}")
    return own, text


def parameters(text):
    return taken_apart(text)[0]


def normalise(text):
    """The scaffold's own text, if nothing but this project's own values was changed."""
    return taken_apart(text)[1]


def version(text):
    m = VERSION_LINE.match(text)
    return int(m.group(1)) if m else None


# Dotted words the scaffold's own files say that are no host: files, settings, the one public archive.
SAYABLE = {
    "gate.sh", "gate.yaml", "forge.py", "readme.md", "docker.sock", "ca-certificates.crt", "gate.lock",
    "gate.lock.holder", "gate.lock.holder.2", "gate.turn", "gate.result", "gate.flock-probe", "sources.list",
    "sources.list.d",
    "http.extraheader", "advice.detachedhead", "steps.tag.outputs.build", "steps.tag.outputs.tag",
    "needs.image.outputs.tag", "job.status", "urllib.error", "urllib.request", "os.environ", "sys.exit",
    "re.fullmatch", "json.dumps", "urllib.request.request", "urllib.request.urlopen", "urllib.error.httperror",
    "err.code", "r.status", "ran.group", "gate.project", "gate.branch", "gate.who", "gate.from", "gate.sha",
    "gate.run", "gate.started", "snapshot.debian.org", "mirror-image.sh", "steps.tag.outputs.tag",
}
URLS = ("http://snapshot.debian.org/",)


def private(text, sayable=(), urls=()):
    """What TEXT holds that these files must not: a URL, a dotted address, a host or registry with a port, a
    home path, a host with its domain. SAYABLE and URLS are what it may name besides the scaffold's own."""
    for u in tuple(urls) + URLS + tuple(URLS_HERE):
        text = text.replace(u, "")
    low = re.sub(r"\$\{\{.*?\}\}", "", text).lower()
    found = []
    if "://" in low:
        found.append("a URL (://)")
    if re.search(r"(?<![\d.])\d{1,3}(\.\d{1,3}){3}(?![\d.])", low):
        found.append("a dotted address")
    found += [f"a host or registry with a port: {m}"
              for m in re.findall(r"(?<![\w.-])(?=[a-z0-9.-]*[a-z])[a-z0-9.-]+:\d{2,5}(?![\d:])", low)]
    found += [f"a home path: {m}" for m in re.findall(r"/(?:home|users)/[a-z0-9_.-]+", low)]
    allowed = SAYABLE | {w.lower() for w in set(sayable) | set(SAYABLE_HERE)}
    found += [f"a host with a domain? {m}" for m in
              re.findall(r"(?<![\w.-])[a-z0-9-]+(?:\.[a-z0-9-]+)+(?![\w-]|\.\w)", low)
              if m not in allowed and re.search("[a-z]", m)]
    return found


def dotted_words(text):
    """The dotted words of TEXT (a command, a path): what this project's own values make sayable."""
    return set(re.findall(r"[A-Za-z0-9_-]+(?:\.[A-Za-z0-9_-]+)+", text))


def linked(top, paths):
    """Those of PATHS (inside the folder TOP) that are a link or are under a folder that is one, each with the
    part that is the link: `path (part)`. `forge.py gate init` asks this too."""
    found = []
    for path in paths:
        parts = path.split("/")
        for n in range(1, len(parts) + 1):
            part = "/".join(parts[:n])
            if os.path.islink(os.path.join(top, part)):
                found.append(f"{path} ({part})")
                break
    return found


def root():
    """The repository's root: the nearest folder above this file that holds the workflow."""
    here = os.path.dirname(os.path.abspath(__file__))
    while not os.path.isfile(os.path.join(here, WORKFLOW)):
        up = os.path.dirname(here)
        assert up != here, f"no {WORKFLOW} above {__file__}"
        here = up
    return here


def read(*parts):
    with open(os.path.join(root(), *parts), encoding="utf-8") as f:
        return f.read()


def test_the_workflow_is_the_scaffolds_text():
    text = read(WORKFLOW)
    assert version(text) == SCAFFOLD, (
        f"the workflow's first line names scaffold {version(text)} and this test holds {SCAFFOLD}: the two are "
        "written together by `forge.py gate init`")
    assert hashlib.sha256(normalise(text).encode()).hexdigest() == PINNED, (
        f"the workflow is not the sdlc gate scaffold's text at version {SCAFFOLD}: something besides the default "
        "command, the Dockerfile's path, the image's name, the test's path, the image files, the gate job's time "
        "limit and the Docker socket's two lines was changed by hand. The steps are the forge repository's and are "
        "changed there first (`forge.py gate init --check` says the same)")


def test_this_projects_own_values_are_ones_gate_init_would_write():
    own = parameters(read(WORKFLOW))            # a ValueError says which value, and why
    assert bad_command(json.loads(own["command"])) is None


def test_the_dockerfile_is_the_whole_image():
    own = parameters(read(WORKFLOW))
    path, image_files = own["dockerfile"], own["image_files"].split()
    lines = [ln.strip() for ln in read(path).split("\n") if ln.strip() and not ln.strip().startswith("#")]
    base = re.findall(r"(?m)^ARG BASE=(.*)$", read(path))
    assert len(base) == 1 and re.fullmatch(r"[A-Za-z0-9._/-]+:[A-Za-z0-9._-]+@sha256:[0-9a-f]{64}", base[0]), (
        f"{path}: one `ARG BASE=<name>:<tag>@sha256:<digest>` line, at the start of a line, with no quotes: the "
        f"workflow's build reads it with sed and takes the base from the registry's copy: {base}")
    assert len([ln for ln in lines if re.match(r"ARG\s+BASE\b", ln)]) == 1, f"{path}: BASE is declared once"
    froms = [ln for ln in lines if ln.upper().startswith("FROM")]
    assert froms in (["FROM $BASE"], ["FROM ${BASE}"]), f"{path}: one FROM, the BASE argument: {froms}"
    # the instructions, with their continued lines joined
    whole = re.sub(r"\\\n", " ", "\n".join(ln for ln in read(path).split("\n") if not ln.strip().startswith("#")))
    lines = [ln.strip() for ln in whole.split("\n") if ln.strip()]
    mounts = [m for ln in lines for m in re.findall(r"--mount=(\S+)", ln)]
    secret = [m for m in mounts if re.fullmatch(r"type=secret,id=(%s)(,[a-z]+(=[^,]+)?)*" % "|".join(DATA_SECRETS), m)]
    bind = [m for m in mounts if re.match(r"type=bind\b", m) and "from=" not in m]
    other = [m for m in mounts if m not in secret and m not in bind]
    assert not other, (
        f"{path}: a mount is `--mount=type=secret,id=<one of {', '.join(DATA_SECRETS)}>` or, with image files, "
        f"`--mount=type=bind,...` of the build's context; nothing else is mounted into the build: {other}")
    # from the build's context: a COPY that names no other image, an ADD of anything but a URL, a bind mount
    brought = [ln for ln in lines if re.match(r"COPY\b(?!.*\s--from=)", ln, re.I)
               or (re.match(r"ADD\b", ln, re.I) and not re.match(r"ADD(\s+--\S+)*\s+[a-z+]+://", ln, re.I))] + bind
    assert image_files or not brought, (
        f"{path}: the workflow names no image files, so the image's tag is this file's SHA-256 and it is built "
        f"with no build context: nothing can be copied or bind-mounted in ({brought}). A file of the repository "
        "the build reads is named with `gate init --image-file`: the tag then covers it")
    links = linked(root(), image_files)
    assert not links, (
        f"an image file is a file of the repository itself, not a link and not under a folder that is one (a link "
        f"can lead out of the checkout, and the workflow's image job refuses it): {links}")
    missing = [f for f in image_files if not os.path.isfile(os.path.join(root(), f))]
    assert not missing, f"the workflow's image files are not all files in this repository: {missing}"
    assert path not in image_files, f"{path} is the Dockerfile: the tag covers it already, and it is no image file"
    named = [ln for ln in lines if re.match(r"(ARG|ENV)\b", ln, re.I) and any(s in ln for s in DATA_SECRETS)]
    assert not named, (
        f"{path}: the data settings reach the build only as secrets (`RUN --mount=type=secret,id=...`), never as "
        f"a build argument or in the image's environment: {named}")


def test_nothing_private():
    text = read(WORKFLOW)
    own = parameters(text)
    path = own["dockerfile"]
    # this project's own values are sayable: the words of its command and paths, the image's name
    words = dotted_words(json.loads(own["command"])) | dotted_words(path) | {
        own["name"], own["name"] + "-builder", os.path.basename(__file__)} | dotted_words(own["test"]) \
        | dotted_words(own["image_files"])
    files = {WORKFLOW: text, path: read(path)}
    runbook = os.path.join(os.path.dirname(path), "README.md")
    if os.path.isfile(os.path.join(root(), runbook)):
        files[runbook] = read(runbook)
    for name, body in files.items():
        found = private(body, sayable=words)
        assert not found, (
            f"{name} names something private, or a dotted word nobody has looked at yet: {found}. A word that is "
            "no host goes into SAYABLE_HERE in this file")
    for planted in ("buildhost.example", "10.1.2.3", "registry.example:8443/ci/x", "/home/someone/x", "x://y"):
        assert private(f"# see {planted} for it\n"), f"the check for private names misses {planted}"


TESTS = (test_the_workflow_is_the_scaffolds_text, test_this_projects_own_values_are_ones_gate_init_would_write,
         test_the_dockerfile_is_the_whole_image, test_nothing_private)


def main():
    failed = 0
    for test in TESTS:
        try:
            test()
        except (AssertionError, ValueError, OSError) as e:
            failed += 1
            print(f"FAIL: {test.__name__}: {e}")
    print(f"test_gate: {len(TESTS) - failed} of {len(TESTS)} passed (sdlc gate scaffold {SCAFFOLD})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
