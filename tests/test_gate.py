#!/usr/bin/env python3
"""This repository's gate, a job on the fleet's Actions runner: .gitea/workflows/gate.yaml and
tools/builder/Dockerfile.

Nothing here reaches a host, a Docker daemon, a registry or the forge. The workflow is read as text, and its steps
are run as the runner runs them (a POSIX sh, and bash), against temporary folders: a real lock, a `docker` that
only writes down what it was asked, and a local stand-in for the forge's API.

What is held:
- the workflow starts on request only, has its two inputs and no `uses:`; every job and step has exactly the keys
  written here; every secret is where it is expected and nowhere else; no script has an expression in its text;
- nothing private is named: in the workflow, the Dockerfile, the runbook, and what AGENTS.md and README.md say of
  the gate;
- the steps copied from the forge repository's workflow are equal to that text at one commit, byte for byte;
- the mark on the commit: only for the default command that ran to its end, and never from an earlier run's result;
- the image's tag is the Dockerfile's SHA-256 and changes when the file does; the image is built only when the
  registry has none, under the host's gate lock, and no login is left behind: when a step fails, and when it is
  signalled;
- the Dockerfile: one base by digest, nothing copied or mounted in, every package from one moment of the archive;
- the documents say one thing of the gate: AGENTS.md names the run on the runner, with the workflow's own default
  command, and none of them still calls that run a try.

    python3 -I tests/test_gate.py             on a developer's machine: a part whose tool is missing is skipped, and named
    python3 -I tests/test_gate.py --strict    in tools/check.sh: a missing tool is a failure

Standard library only. The steps need sh, bash, git, sha256sum and a flock (util-linux's). The gate's environments
have them all, so there a missing one fails the gate (--strict); elsewhere it only skips what needs it.
"""

import argparse
import hashlib
import http.server
import os
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WF_PATH = os.path.join(ROOT, ".gitea", "workflows", "gate.yaml")
DOCKERFILE = os.path.join(ROOT, "tools", "builder", "Dockerfile")
RUNBOOK = os.path.join(ROOT, "tools", "builder", "README.md")
SOCKET = "/var/run/docker.sock"
AGENTS = os.path.join(ROOT, "AGENTS.md")
README = os.path.join(ROOT, "README.md")
# the two ways a runner starts a `run:` step
SHELLS = {"sh": ["sh", "-e", "-c"], "bash": ["bash", "--noprofile", "--norc", "-e", "-o", "pipefail", "-c"]}

# The copied steps' scripts, as SHA-256 of each `run:` text in the forge repository's .gitea/workflows/gate.yaml as
# last changed in its commit cf02376. What this holds: these steps here are equal to that file at that one commit,
# so an edit to one of them here is caught. What it does not do: follow the forge. When the forge's workflow
# changes, nothing here notices; this copy is then brought level by a pull request here that changes the texts and
# these values together (the runbook, "The copied steps").
#
# What that text has done on a build host (2026-12-27). In the forge's runs 6 to 9, recorded on forge issue 14:
# the checkout; the wait in the lock's queue behind other projects' gate.sh runs, and the lock got in its turn;
# the holder's record (a gate.sh run was refused, naming the job); the command run, with exit 0 and with exit 1; a
# cancel while the command ran, which left nothing behind; the last step's `NO mark` paths. In this repository's
# Actions runs 11 and 12, recorded on issue 13: posting a mark, `failure` and `success`. That repository's tests
# run these scripts against a held lock, a later waiter and the wait's limit; here they only have to be the same
# text.
PROVEN = {
    "checkout": "7a52f1024e922fb2d3392ff5f91946048765d62cc41588cd1217a02f9913cc99",
    "gate": "2aaea2cbf351f541678d7e2adb548c402dfe18b9a666b4ed6818ccc7e0f2c701",
    "commit status": "e9055e87f9b179fe6ae37c3ee3c62e9a70b309045042b625c98c9a07c4087ff6",
}

failures = []
skipped = []
count = 0
strict = False


def check(cond, what):
    global count
    count += 1
    if not cond:
        failures.append(what)
        print("FAIL:", what)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


# ---- reading the workflow: the small part of YAML it is written in ----

def read_yaml(text):
    """Block mappings, block sequences, `|` scalars, plain and "quoted" scalars, whole-line comments. Every value
    is a string. Anything else (flow collections, anchors, folded scalars, a comment after a value, a tab) is an
    error, so that this reader and the runner's never read the file differently without this test saying so."""
    lines = text.split("\n")
    if "\t" in text:
        raise ValueError("a tab in the workflow")

    def indent(s):
        return len(s) - len(s.lstrip(" "))

    def skip(i):
        while i < len(lines) and (not lines[i].strip() or lines[i].lstrip().startswith("#")):
            i += 1
        return i

    def scalar(s, i):
        s = s.strip()
        if s.startswith('"'):
            if not (len(s) >= 2 and s.endswith('"')) or "\\" in s or '"' in s[1:-1]:
                raise ValueError(f"line {i + 1}: a quoted scalar this reader does not take: {s}")
            return s[1:-1]
        if not s or s[0] in "[{&*!>'%@`|#" or " #" in s or s.endswith(":") or ": " in s:
            raise ValueError(f"line {i + 1}: a scalar this reader does not take: {s}")
        return s

    def block_scalar(i, n):
        body = []
        while i < len(lines) and (not lines[i].strip() or indent(lines[i]) > n):
            body.append(lines[i])
            i += 1
        while body and not body[-1].strip():
            body.pop()
        cut = indent(body[0])
        if any(b.strip() and indent(b) < cut for b in body):
            raise ValueError(f"line {i}: a block scalar's line is indented less than its first")
        return "\n".join(b[cut:] for b in body) + "\n", i

    def mapping(i, n):
        out = {}
        while True:
            i = skip(i)
            if i >= len(lines) or indent(lines[i]) < n:
                return out, i
            m = re.fullmatch(r"([A-Za-z_][\w-]*):(?: (.*))?", lines[i][n:]) if indent(lines[i]) == n else None
            if not m or m.group(1) in out:
                raise ValueError(f"line {i + 1}: not a `key: value` at indent {n}: {lines[i]}")
            key, val = m.group(1), m.group(2)
            if val is None:
                j = skip(i + 1)
                if j >= len(lines) or indent(lines[j]) <= n:
                    raise ValueError(f"line {i + 1}: {key} has no value")
                out[key], i = node(j, indent(lines[j]))
            elif val.strip() == "|":
                out[key], i = block_scalar(i + 1, n)
            else:
                out[key], i = scalar(val, i), i + 1

    def sequence(i, n):
        out = []
        while True:
            i = skip(i)
            if i >= len(lines) or indent(lines[i]) < n:
                return out, i
            if indent(lines[i]) != n or not lines[i][n:].startswith("- "):
                raise ValueError(f"line {i + 1}: not a `- item` at indent {n}: {lines[i]}")
            item = lines[i][n + 2:]
            if re.match(r"[A-Za-z_][\w-]*:( |$)", item):
                lines[i] = " " * (n + 2) + item             # the item is a mapping that starts on the dash's line
                val, i = mapping(i, n + 2)
            else:
                val, i = scalar(item, i), i + 1
            out.append(val)

    def node(i, n):
        return sequence(i, n) if lines[i][n:].startswith("- ") else mapping(i, n)

    doc, end = mapping(0, 0)
    if skip(end) < len(lines):
        raise ValueError(f"line {end + 1}: not read")
    return doc


def walk(node):
    if isinstance(node, dict):
        for k, v in node.items():
            yield k
            yield from walk(v)
    elif isinstance(node, list):
        for v in node:
            yield from walk(v)


WF_TEXT = read(WF_PATH)
WF = read_yaml(WF_TEXT)
JOBS = WF["jobs"]
IMAGE = {s["name"]: s for s in JOBS["image"]["steps"]}
GATE = {s["name"]: s for s in JOBS["gate"]["steps"]}
DEFAULT_CMD = WF["on"]["workflow_dispatch"]["inputs"]["command"]["default"]


# ---- nothing private ----

# Dotted words these files say that are no host: files, settings, expressions. A new dotted word fails this test
# until someone has looked at it and put it here. A word with no letter in it (a version) is not looked at.
SAYABLE = {
    # files and folders
    "gate.sh", "check.sh", "fuse-check.sh", "gate.yaml", "agents.md", "readme.md", "docker.sock", "forge.py",
    "ca-certificates.crt", "config.json", "gate.lock", "gate.result", "log.c", "sources.list", "sources.list.d",
    # git's and the workflow's own names
    "http.extraheader", "advice.detachedhead", "steps.tag.outputs.build", "steps.tag.outputs.tag",
    "needs.image.outputs.tag", "container.image", "container.credentials", "job.status",
    # the one public site: Debian's snapshot archive
    "snapshot.debian.org",
}


def private(text, dotted=True, urls=()):
    """What TEXT holds that a file of a public repository must not: a URL, a dotted address, a registry or host
    with a port, a home path, a host with its domain. URLS are the public ones the file may name."""
    for u in urls:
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
    if dotted:
        found += [f"a host with a domain? {m}" for m in
                  re.findall(r"(?<![\w.-])[a-z0-9-]+(?:\.[a-z0-9-]+)+(?![\w-]|\.\w)", low)
                  if m not in SAYABLE and re.search("[a-z]", m)]
    return found


def said_of_the_gate():
    """What AGENTS.md and README.md say of the gate: the parts this test reads. Missing, a failure."""
    out = {}
    m = re.search(r"^- \*\*The gate is .*?(?=^- \*\*|^## )", read(AGENTS), re.M | re.S)
    out["AGENTS.md, the gate"] = m.group(0) if m else None
    readme = read(README)
    m = re.search(r"^\*\*The gate, at a branch's end.*?(?=^\s*$)", readme, re.M | re.S)
    out["README.md, the gate"] = m.group(0) if m else None
    rows = [ln for ln in readme.split("\n") if ln.startswith("| [`tools/builder/`]")]
    out["README.md, the table's row"] = rows[0] if len(rows) == 1 else None
    return out


COPIED = (("image", "checkout"), ("image", "build"), ("gate", "checkout"), ("gate", "gate"), ("gate", "commit status"))


def test_nothing_private():
    mine = WF_TEXT
    for job, name in COPIED:
        run = {"image": IMAGE, "gate": GATE}[job][name]["run"]
        mine = mine.replace("\n".join("          " + ln if ln else "" for ln in run.split("\n")), "")
    check(len(mine) < len(WF_TEXT) - 6000, "the copied steps' text was not found in the file as the reader gave it")
    check(not private(mine), f"the workflow names something private: {private(mine)}")
    check(not private(WF_TEXT, dotted=False), f"the workflow names something private: {private(WF_TEXT, dotted=False)}")
    # the same check, with one made-up thing of each kind planted
    for planted in ("buildhost.example", "10.1.2.3", "registry.example:8443/ci/x", "reg:5000/x", "/home/someone/x",
                    "/Users/someone/x", "x://y"):
        check(private(mine + f"\n# see {planted} for it\n"), f"the check for private names misses {planted}")
    check(not private("at 12:00:00 UTC run tools/check.sh 1.8.0; see gate.yaml and ${{ vars.CI_REGISTRY }}/ci/x:${{ a.b }}"),
          "the check for private names takes a time, a version, a file or an expression for one")
    # the image's file, the runbook, and what the two documents say of the gate: the same, host names included
    docs = {"the Dockerfile": read(DOCKERFILE), "the runbook": read(RUNBOOK), **said_of_the_gate()}
    for name, text in docs.items():
        check(text is not None, f"{name}: not found, so it was not read")
        found = private(text or "", urls=("http://snapshot.debian.org/",) if name == "the Dockerfile" else ())
        check(not found, f"{name} names something private: {found}")


# ---- which run is the gate ----

def test_the_documents_name_one_gate():
    """AGENTS.md is what makes a run the gate (a project's gate is what its instructions file says it is), so its
    gate line has to name the run this workflow gives: the runner, started and followed with forge.py, the
    workflow's own default command, the mark. And no document still says what was true during the trial."""
    said = said_of_the_gate()
    agents = " ".join((said["AGENTS.md, the gate"] or "").split())
    check(agents.startswith("- **The gate is a run of the workflow's default command on the fleet's Actions runner"),
          "AGENTS.md's gate line does not say the gate is a run on the runner")
    for words in ('forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)"', "forge.py gate wait oofs <run> --limit",
                  f"its default command is `{DEFAULT_CMD}`", "the mark `gate`", f"gate.sh --host any LOG {DEFAULT_CMD}"):
        check(words in agents, f"AGENTS.md's gate line does not have: {words}")
    readme = " ".join((said["README.md, the gate"] or "").split())
    check("on the fleet's Actions runner" in readme and "forge.py gate start oofs" in readme and "the fallback" in readme,
          "README.md's paragraph of the gate does not name the runner, how a run is started, and the fallback")
    stale = ("until the owner says otherwise", "second opinion", "is a try, not", "a try until", "a try and not the gate until",
             "never yet run", "not the gate of record")
    for name, text in (("AGENTS.md", read(AGENTS)), ("README.md", read(README)), ("the runbook", read(RUNBOOK)),
                       ("the workflow", WF_TEXT)):
        found = [w for w in stale if w in " ".join(text.lower().split())]
        check(not found, f"{name} still says of the runner what was true before it was the gate: {found}")


# ---- the workflow's shape ----

def leaves(node, path=""):
    if isinstance(node, dict):
        for k, v in node.items():
            yield from leaves(v, f"{path}/{k}")
    elif isinstance(node, list):
        for i, v in enumerate(node):
            name = v["name"] if isinstance(v, dict) and "name" in v else str(i)
            yield from leaves(v, f"{path}/{name}")
    else:
        yield path, node


# every place a secret may be: the two logins the runner pulls with, the push login in the image job's two steps,
# the job's token in the checkouts and the mark's step. Anywhere else (the workflow's or a job's `env`, the gate
# command's environment, a script's text) is a failure.
PULL = {"username": "${{ secrets.CI_PULL_USER }}", "password": "${{ secrets.CI_PULL_TOKEN }}"}
SECRETS = {
    "/jobs/image/container/credentials/username": PULL["username"],
    "/jobs/image/container/credentials/password": PULL["password"],
    "/jobs/gate/container/credentials/username": PULL["username"],
    "/jobs/gate/container/credentials/password": PULL["password"],
    "/jobs/image/steps/checkout/env/TOKEN": "${{ secrets.GITEA_TOKEN }}",
    "/jobs/image/steps/tag/env/PUSH_USER": "${{ secrets.CI_PUSH_USER }}",
    "/jobs/image/steps/tag/env/PUSH_TOKEN": "${{ secrets.CI_PUSH_TOKEN }}",
    "/jobs/image/steps/build/env/PUSH_USER": "${{ secrets.CI_PUSH_USER }}",
    "/jobs/image/steps/build/env/PUSH_TOKEN": "${{ secrets.CI_PUSH_TOKEN }}",
    "/jobs/gate/steps/checkout/env/TOKEN": "${{ secrets.GITEA_TOKEN }}",
    "/jobs/gate/steps/commit status/env/TOKEN": "${{ secrets.GITEA_TOKEN }}",
}
# every key of every job and step: one more (an `if:` on the gate job, an `env:` on a job, `options:` on a
# container, `shell:` or `continue-on-error:` on a step) is a failure until it is written here
JOB_KEYS = {"image": {"runs-on", "timeout-minutes", "container", "outputs", "steps"},
            "gate": {"needs", "runs-on", "timeout-minutes", "container", "steps"}}
STEP_KEYS = {"image": {"checkout": {"name", "env", "run"}, "tag": {"name", "id", "env", "run"},
                       "build": {"name", "if", "env", "run"}},
             "gate": {"no earlier result": {"name", "run"}, "checkout": {"name", "env", "run"},
                      "gate": {"name", "env", "run"}, "commit status": {"name", "if", "env", "run"}}}


def test_shape():
    check(set(WF) == {"name", "on", "concurrency", "env", "jobs"}, f"the workflow's keys: {set(WF)}")
    check(set(WF["on"]) == {"workflow_dispatch"}, "the gate starts on request only")
    inputs = WF["on"]["workflow_dispatch"]["inputs"]
    check(set(inputs) == {"command", "runner"}, "the two inputs")
    check(DEFAULT_CMD == "tools/check.sh" and WF["env"]["GATE_DEFAULT_CMD"] == DEFAULT_CMD,
          "the mark is for the default command only: the input's default and GATE_DEFAULT_CMD are one text")
    check(WF["env"] == {"SOURCE_DATE_EPOCH": "1796385600", "GATE_DEFAULT_CMD": DEFAULT_CMD},
          f"the workflow's env is the fleet's fixed test time and the default command, nothing else: {WF['env']}")
    check(inputs["runner"]["default"] == "build", "the runner input's default")
    check(WF["concurrency"] == {"group": "gate-${{ gitea.ref }}"}, "one gate at a time for a ref")
    check("uses" not in set(walk(WF)), "no `uses:`: no action is fetched from anywhere")
    check(list(JOBS) == ["image", "gate"] and JOBS["gate"]["needs"] == "image", "two jobs, the gate after the image")
    check(all(j["runs-on"] == "${{ inputs.runner }}" for j in JOBS.values()), "both jobs run where the input says")
    for job, steps in (("image", IMAGE), ("gate", GATE)):
        check(set(JOBS[job]) == JOB_KEYS[job], f"job {job}: its keys are {sorted(JOBS[job])}")
        check(list(steps) == list(STEP_KEYS[job]) and len(JOBS[job]["steps"]) == len(steps), f"job {job}: its steps are {list(steps)}")
        for name, step in steps.items():
            check(set(step) == STEP_KEYS[job].get(name), f"job {job}, step {name}: its keys are {sorted(step)}")

    img, gate = JOBS["image"]["container"], JOBS["gate"]["container"]
    check(img == {"image": "${{ vars.CI_TOOLS_IMAGE }}", "credentials": PULL, "volumes": [f"{SOCKET}:{SOCKET}"]},
          "the image job: the tools image from a variable, the pull login, the host's Docker socket and nothing else")
    check(gate == {"image": "${{ vars.CI_REGISTRY }}/ci/oofs-builder:${{ needs.image.outputs.tag }}", "credentials": PULL},
          "the gate job: the builder image of the tag the image job made, the pull login; no volume, no socket, no options")
    check(WF_TEXT.count(SOCKET + ":") == 1, "the Docker socket is asked for once")
    check(JOBS["image"]["outputs"] == {"tag": "${{ steps.tag.outputs.tag }}"} and IMAGE["tag"]["id"] == "tag",
          "the tag is the image job's output")

    check(IMAGE["build"]["if"] == "steps.tag.outputs.build == 'true'", "a build only when the registry has none")
    check(GATE["commit status"]["if"] == "always()", "the mark's step runs after a failed gate too")
    for name, step in (("image/build", IMAGE["build"]), ("gate/gate", GATE["gate"])):
        wait = int(step["env"]["GATE_WAIT"])
        check(wait == 1800 and step["env"]["GATE_POLL"] == "5", f"{name}: the wait for the lock is gate.sh's")
    check(int(JOBS["gate"]["timeout-minutes"]) * 60 >= 1800 + 3600, "after a full wait for the lock the command has an hour")
    check(int(JOBS["image"]["timeout-minutes"]) * 60 >= 1800 + 1800, "after a full wait the build has half an hour")

    # secrets and variables: each where it is expected, and nowhere else
    found = {p: v for p, v in leaves(WF) if "secrets." in v}
    check(found == SECRETS, f"a secret is somewhere it is not expected, or missing: {sorted(set(found.items()) ^ set(SECRETS.items()))}")
    check(set(re.findall(r"vars\.(\w+)", WF_TEXT)) == {"CI_REGISTRY", "CI_TOOLS_IMAGE"}, "the variables")
    # a script's text has no expression in it: the runner would paste a value (a secret, an input) into the script
    # (the image job's build command is a script too, written in the step's env)
    scripts = {p: v for p, v in leaves(WF) if p.endswith("/run") or p == "/jobs/image/steps/build/env/GATE_CMD"}
    check(len(scripts) == 8, f"the scripts: {sorted(scripts)}")
    for p, v in scripts.items():
        check("${{" not in v, f"{p}: an expression inside a script's text")
    check(not [p for p, v in leaves(WF) if re.search(r"token|secret|password", v, re.I) and "${{" in v and p not in SECRETS and p not in scripts],
          "a token reaches a place that is not a secret's")


def test_copied_steps_are_the_forges_text():
    def sha(s):
        return hashlib.sha256(s.encode()).hexdigest()

    check(sha(IMAGE["checkout"]["run"]) == PROVEN["checkout"], "the image job's checkout is not the forge's text")
    check(sha(GATE["checkout"]["run"]) == PROVEN["checkout"], "the gate job's checkout is not the forge's text")
    check(sha(GATE["gate"]["run"]) == PROVEN["gate"], "the gate step is not the forge's text")
    check(IMAGE["build"]["run"] == GATE["gate"]["run"], "the build takes the host's lock by the gate step's own script")
    check(sha(GATE["commit status"]["run"]) == PROVEN["commit status"], "the mark's step is not the forge's text")
    co = {"REPO_URL": "${{ gitea.server_url }}/${{ gitea.repository }}.git", "SHA": "${{ gitea.sha }}", "TOKEN": "${{ secrets.GITEA_TOKEN }}"}
    check(IMAGE["checkout"]["env"] == co and GATE["checkout"]["env"] == co, "both checkouts: the server's own URL, the dispatched commit")
    what = "${{ gitea.repository }} (${{ gitea.ref_name }}) from ${{ gitea.actor }}@actions-run-${{ gitea.run_id }}"
    check(GATE["gate"]["env"] == {"GATE_CMD": "${{ inputs.command }}", "GATE_WAIT": "1800", "GATE_POLL": "5", "WHAT": what},
          "the gate step's environment is the forge's")
    check(IMAGE["build"]["env"]["WHAT"] == what, "the build's holder record is in the same form")
    check(GATE["commit status"]["env"] == {
        "API": "${{ gitea.api_url }}", "REPO": "${{ gitea.repository }}", "SHA": "${{ gitea.sha }}",
        "TOKEN": "${{ secrets.GITEA_TOKEN }}", "RESULT": "${{ job.status }}", "RUN": "${{ gitea.run_id }}",
        "GATE_CMD": "${{ inputs.command }}", "SSL_CERT_FILE": "/etc/ssl/certs/ca-certificates.crt"},
        "the mark step's environment is the forge's")


# ---- running the steps ----

def run_step(shell, script, cwd, **env):
    r = subprocess.run([*SHELLS[shell], script], cwd=cwd, capture_output=True, text=True, timeout=120, check=False,
                       env={**os.environ, **env})
    return r.returncode, r.stdout + r.stderr


def have(*tools):
    """True when every tool is here. A missing one skips the part that needs it, and in --strict fails."""
    missing = [t for t in tools if not shutil.which(t)]
    if missing:
        where = f"{sys._getframe(1).f_code.co_name}: no {', '.join(missing)} here"
        if strict:
            check(False, f"{where}: with --strict a missing tool is a failure, and the part was not run")
        else:
            skipped.append(where)
    return not missing


def mark_step(t, shell, code, cmd, result, ran):
    """The last step against a local stand-in for the API. Returns (status, output, the request it got or {})."""
    seen = {}

    class H(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            seen.update(path=self.path, auth=self.headers["Authorization"],
                        body=self.rfile.read(int(self.headers["Content-Length"])).decode())
            self.send_response(code)
            self.end_headers()

        def log_message(self, *a):
            pass

    res = os.path.join(t, "gate.result")
    if os.path.exists(res):
        os.unlink(res)
    if ran is not None:
        with open(res, "w") as f:
            f.write(ran)
    srv = http.server.HTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True).start()
    try:
        rc, out = run_step(shell, GATE["commit status"]["run"], t, API=f"http://127.0.0.1:{srv.server_port}/api/v1",
                           REPO="o/r", SHA="a" * 40, TOKEN="job-token", RESULT=result, RUN="7", GATE_CMD=cmd,
                           GATE_DEFAULT_CMD=WF["env"]["GATE_DEFAULT_CMD"])
    finally:
        srv.shutdown()
        srv.server_close()
    check("job-token" not in out, "the mark step printed the job's token")
    return rc, out, seen


def test_the_mark():
    """Context `gate`, for the default command that ran to its end; nothing for a try or for a command that never
    ran; a refusal by the forge is said and does not fail the job."""
    if not have("bash"):
        return
    sha = "a" * 40
    with tempfile.TemporaryDirectory() as t:
        for shell in SHELLS:
            for code, result, ran, state, says in (
                    (201, "success", "exit 0\n", "success", "commit status 'success' posted"),
                    (201, "failure", "exit 1\n", "failure", "commit status 'failure' posted"),
                    (403, "success", "exit 0\n", "success", "REFUSED: the job's token could not post the commit status (HTTP 403)")):
                rc, out, seen = mark_step(t, shell, code, DEFAULT_CMD, result, ran)
                what = f"the mark ({shell}, {result}, HTTP {code})"
                check(rc == 0 and says in out, f"{what}: {out}")
                check(seen.get("path") == f"/api/v1/repos/o/r/statuses/{sha}" and seen.get("auth") == "token job-token", f"{what}: where it went")
                body = seen.get("body", "")
                check(f'"state": "{state}"' in body and '"context": "gate"' in body
                      and f'"description": "gate {state}: {ran.strip()} (Actions run 7)"' in body, f"{what}: what it said: {body}")
            for cmd, result, ran, says in (
                    ("git --version", "success", "exit 0\n", "the command was not the workflow's default"),
                    ("tools/check.sh --long", "success", "exit 0\n", "the command was not the workflow's default"),
                    ("false", "failure", "exit 1\n", "the command was not the workflow's default"),
                    (DEFAULT_CMD, "failure", None, "the gate's command did not run to its end (job failure)"),
                    (DEFAULT_CMD, "cancelled", None, "the gate's command did not run to its end (job cancelled)"),
                    (DEFAULT_CMD, "cancelled", "exit 0\n", "the job is cancelled")):
                rc, out, seen = mark_step(t, shell, 201, cmd, result, ran)
                check(rc == 0 and f"gate: NO mark on {sha}: {says}" in out and seen == {},
                      f"no mark ({shell}, {cmd!r}, {result}, ran {ran!r}): {out} {seen}")


DOCKER = r"""#!/bin/sh
# docker, as the image job uses it: it writes down what it was asked and what it was given, and does nothing
printf '%s\n' "$*" >> "$T/docker.calls"
printf '%s\n' "${DOCKER_CONFIG:-}" >> "$T/docker.configs"
case "$1" in
  login) cat > "$T/login.stdin"; [ ! -e "$T/login-fails" ] || { echo "Error: unauthorized" >&2; exit 1; }
         echo secret-login > "$DOCKER_CONFIG/config.json" ;;
  pull)  [ -e "$DOCKER_CONFIG/config.json" ] || exit 9
         # a pull that takes its time: it says that it is under way, and goes on when it is told to
         [ ! -e "$T/pull-waits" ] || { echo up > "$T/ready"; cat "$T/go" > /dev/null; }
         [ ! -e "$T/registry-has-none" ] || { echo "Error: manifest unknown" >&2; exit 1; }; echo pulled ;;
  build) sha256sum | cut -c1-64 > "$T/build.stdin"; [ ! -e "$T/build-fails" ] || exit 1 ;;
  push)  [ -e "$DOCKER_CONFIG/config.json" ] || exit 9; echo pushed ;;
esac
exit 0
"""


class Job:
    """The image job's folder: `src` with the Dockerfile, a docker that does nothing, the host's gate lock."""

    def __init__(self, t):
        self.t = t
        os.makedirs(os.path.join(t, "src", "tools", "builder"))
        self.dockerfile = os.path.join(t, "src", "tools", "builder", "Dockerfile")
        shutil.copy(DOCKERFILE, self.dockerfile)
        os.mkdir(os.path.join(t, "bin"))
        os.mkdir(os.path.join(t, "tmp"))
        with open(os.path.join(t, "bin", "docker"), "w") as f:
            f.write(DOCKER)
        os.chmod(os.path.join(t, "bin", "docker"), 0o755)
        self.gate = os.path.join(t, "gate")
        os.mkdir(self.gate)
        for name in ("gate.lock", "gate.lock.holder"):
            open(os.path.join(self.gate, name), "w").close()
        self.env = dict(T=t, PATH=f"{os.path.join(t, 'bin')}:{os.environ['PATH']}", TMPDIR=os.path.join(t, "tmp"),
                        REGISTRY="registry.example", PUSH_USER="robot$push", PUSH_TOKEN="s3cret-token",
                        GITHUB_OUTPUT=os.path.join(t, "output"))

    def flag(self, name, on=True):
        p = os.path.join(self.t, name)
        open(p, "w").close() if on else os.unlink(p)

    def lines(self, name):
        p = os.path.join(self.t, name)
        return read(p).splitlines() if os.path.exists(p) else []

    def forget(self):
        for name in ("docker.calls", "docker.configs", "login.stdin", "build.stdin", "output", "gate.result"):
            if os.path.exists(os.path.join(self.t, name)):
                os.unlink(os.path.join(self.t, name))

    def tag(self):
        return hashlib.sha256(open(self.dockerfile, "rb").read()).hexdigest()         # all 64 digits

    def no_login_left(self, what, out):
        configs = set(self.lines("docker.configs"))
        check(len(configs) == 1 and "" not in configs, f"{what}: every docker call got one Docker config of the step's own: {configs}")
        check(os.listdir(os.path.join(self.t, "tmp")) == [], f"{what}: the login's folder is still there")
        check(self.lines("login.stdin") == ["s3cret-token"], f"{what}: the token goes to docker on its input")
        check("s3cret-token" not in out + "\n".join(self.lines("docker.calls")), f"{what}: the token is in an argument or in the log")

    def tag_step(self, shell):
        self.forget()
        return run_step(shell, IMAGE["tag"]["run"], self.t, **self.env)

    def build_step(self, shell, **over):
        self.forget()
        script = IMAGE["build"]["run"]
        assert script.count("/gate/") == 2
        e = {k: v for k, v in IMAGE["build"]["env"].items() if "${{" not in v}       # GATE_CMD, as the file has it
        return run_step(shell, script.replace("/gate/", self.gate + "/"), self.t,
                        **{**self.env, **e, "WHAT": "oofs (feat/x) from someone@actions-run-7", "GATE_WAIT": "0", **over})


def test_the_tag_and_the_registrys_answer():
    if not have("bash", "sha256sum"):
        return
    for shell in SHELLS:
        with tempfile.TemporaryDirectory() as t:
            j = Job(t)
            rc, out = j.tag_step(shell)
            tag = j.tag()
            what = f"the tag step ({shell}), the registry has the image"
            check(rc == 0 and j.lines("output") == [f"tag={tag}", "build=false"], f"{what}: {out} {j.lines('output')}")
            check(f"the registry has ci/oofs-builder:{tag}" in out and "nothing is built" in out, f"{what}: it says so: {out}")
            check(j.lines("docker.calls") == ["login -u robot$push --password-stdin registry.example",
                                              f"pull -q registry.example/ci/oofs-builder:{tag}"], f"{what}: {j.lines('docker.calls')}")
            j.no_login_left(what, out)

            j.flag("registry-has-none")
            rc, out = j.tag_step(shell)
            what = f"the tag step ({shell}), the registry has none"
            check(rc == 0 and j.lines("output") == [f"tag={tag}", "build=true"], f"{what}: {out} {j.lines('output')}")
            check("manifest unknown" in out and "the next step builds it" in out, f"{what}: docker's words and what follows: {out}")
            check(not [c for c in j.lines("docker.calls") if c.startswith(("build", "push"))], f"{what}: this step builds nothing")
            j.no_login_left(what, out)

            with open(j.dockerfile, "a") as f:
                f.write("# one more line\n")
            rc, out = j.tag_step(shell)
            check(rc == 0 and j.tag() != tag and j.lines("output")[0] == f"tag={j.tag()}", "a changed Dockerfile makes a new tag")

            j.flag("login-fails")
            rc, out = j.tag_step(shell)
            what = f"the tag step ({shell}), a refused login"
            check(rc != 0 and j.lines("output") == [] and len(j.lines("docker.calls")) == 1, f"{what}: it stops there: {out}")
            j.no_login_left(what, out)

            rc, out = run_step(shell, IMAGE["tag"]["run"], t, **{**j.env, "REGISTRY": ""})
            check(rc == 2 and "CI_REGISTRY is not set" in out, f"the tag step ({shell}) without the registry's variable: {out}")


def test_a_signal_to_the_tag_step_leaves_no_login():
    """A real TERM, sent to the step's shell while its pull is under way and the login is in the step's folder.
    A shell acts on a signal when the command it waits for has ended: the pull is then let go, the step ends with
    143, and the folder with the login is gone. Without the step's trap for signals a POSIX sh dies at once and
    runs no exit trap: the login would stay."""
    if not have("bash", "sha256sum"):
        return
    for shell in SHELLS:
        with tempfile.TemporaryDirectory() as t:
            j = Job(t)
            j.flag("pull-waits")
            ready, go = os.path.join(t, "ready"), os.path.join(t, "go")
            os.mkfifo(ready)
            os.mkfifo(go)
            step = subprocess.Popen([*SHELLS[shell], IMAGE["tag"]["run"]], cwd=t, env={**os.environ, **j.env},
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            # wait for the pull to say that it is under way, or for the step to end without ever reaching it
            fd, up, logged_in = os.open(ready, os.O_RDONLY | os.O_NONBLOCK), b"", []
            try:
                while not up.endswith(b"\n") and step.poll() is None:
                    if select.select([fd], [], [], 0.05)[0]:
                        up += os.read(fd, 16)
                if up:
                    logged_in = os.listdir(os.path.join(t, "tmp"))
                    step.send_signal(signal.SIGTERM)
                    with open(go, "w"):                            # the pull ends; the shell now sees the signal
                        pass
            finally:
                os.close(fd)
                out, _ = step.communicate(timeout=60)
            up = up.decode()
            what = f"the tag step ({shell}), a TERM during the pull"
            check(up == "up\n" and len(logged_in) == 1, f"{what}: the login was there when the signal came: {logged_in}")
            check(step.returncode == 143, f"{what}: it ends with 143, not {step.returncode}: {out}")
            check(os.listdir(os.path.join(t, "tmp")) == [], f"{what}: the login's folder is still there")
            check(j.lines("output") == [], f"{what}: it gave a tag after the signal: {j.lines('output')}")


def test_the_build_under_the_hosts_lock():
    """The build step is the gate step's script with the build as its command: it runs under the host's gate lock,
    builds from the Dockerfile alone, pushes, and leaves no login, also when the build fails. While a gate.sh run
    holds the lock nothing is built."""
    if not have("bash", "flock", "sha256sum"):
        return
    for shell in SHELLS:
        with tempfile.TemporaryDirectory() as t:
            j = Job(t)
            tag, ref = j.tag(), f"registry.example/ci/oofs-builder:{j.tag()}"
            lock = os.path.join(j.gate, "gate.lock")
            rc, out = j.build_step(shell)
            what = f"the build step ({shell})"
            check(rc == 0 and "gate: exit 0" in out and f"ci/oofs-builder:{tag} was built and pushed" in out, f"{what}: {out}")
            check(j.lines("docker.calls") == ["login -u robot$push --password-stdin registry.example",
                                              f"build -t {ref} -", f"push -q {ref}"], f"{what}: {j.lines('docker.calls')}")
            check(j.lines("build.stdin") == [hashlib.sha256(open(j.dockerfile, "rb").read()).hexdigest()],
                  f"{what}: the build is from the Dockerfile on docker's input, with no context")
            j.no_login_left(what, out)
            check(read(os.path.join(j.gate, "gate.lock.holder")) == "", f"{what}: the holder's record is emptied afterwards")

            # the command runs with the lock held: a second taker is refused while it runs
            rc, out = j.build_step(shell, GATE_CMD=f"flock -n {lock} true && echo LOCK-FREE || echo LOCK-HELD")
            check(rc == 0 and "LOCK-HELD" in out, f"{what}: the lock is not held while the command runs: {out}")

            j.flag("build-fails")
            rc, out = j.build_step(shell)
            what = f"the build step ({shell}), a failed build"
            check(rc != 0 and not [c for c in j.lines("docker.calls") if c.startswith("push")], f"{what}: nothing is pushed: {out}")
            j.no_login_left(what, out)
            j.flag("build-fails", False)

            holder = subprocess.Popen(["sh", "-c", f'exec 9>> "{lock}" 8>> "{lock}.holder"; flock 9; flock 8; '
                                       f'echo "oofs (main) from a@b, since then" > "{lock}.holder"; echo held; read _; : > "{lock}.holder"'],
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
            try:
                assert holder.stdout.readline().strip() == "held"
                rc, out = j.build_step(shell)
            finally:
                holder.stdin.close()
                holder.wait(timeout=10)
                holder.stdout.close()
            what = f"the build step ({shell}), the lock held by a gate.sh run"
            check(rc == 2 and "still held by oofs (main) from a@b, since then: nothing was run" in out, f"{what}: {out}")
            check(j.lines("docker.calls") == [], f"{what}: docker was called: {j.lines('docker.calls')}")


def test_no_earlier_result():
    """The gate job's first step: a result that an earlier run left in the job's folder is gone before anything
    can fail, so the last step never takes it for this run's and marks a commit whose command never ran."""
    if not have("bash"):
        return
    check(list(GATE)[0] == "no earlier result", "it is the gate job's first step")
    for shell in SHELLS:
        with tempfile.TemporaryDirectory() as t:
            res = os.path.join(t, "gate.result")
            rc, out = run_step(shell, GATE["no earlier result"]["run"], t)
            check(rc == 0, f"the first step ({shell}) with nothing to remove: {out}")
            with open(res, "w") as f:
                f.write("exit 0\n")                               # an earlier run's, of the default command, passed
            rc, out = run_step(shell, GATE["no earlier result"]["run"], t)
            check(rc == 0 and not os.path.exists(res), f"the first step ({shell}) leaves an earlier result: {out}")
            # ... and then this run's checkout fails: the last step finds no result and posts nothing
            rc, out, seen = mark_step(t, shell, 201, DEFAULT_CMD, "failure", None)
            check("the gate's command did not run to its end" in out and seen == {}, f"after it, no mark ({shell}): {out} {seen}")


def instructions(text):
    """A Dockerfile's instructions, in order: (WORD in capitals, the whole instruction with its continued lines)."""
    out, cur = [], None
    for line in text.split("\n"):
        if cur is None:
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            cur = line
        else:
            cur += "\n" + line
        if not line.rstrip().endswith("\\"):
            out.append((cur.split()[0].upper(), cur))
            cur = None
    return out


def test_the_dockerfile():
    text = read(DOCKERFILE)
    ins = instructions(text)
    # exactly these, whatever their case: a second FROM, a COPY or an ADD would bring in what the tag does not cover
    check([w for w, _ in ins] == ["FROM", "ARG", "ARG", "RUN"], f"the Dockerfile's instructions: {[w for w, _ in ins]}")
    body = "\n".join(i for _, i in ins)
    check(not re.search(r"--mount|--from|<<", body, re.I), "a mount, another stage or a here-document brings something in")
    froms = [i.split()[1:] for w, i in ins if w == "FROM"]
    check(len(froms) == 1 and len(froms[0]) == 1 and re.fullmatch(r"[a-z0-9/._-]+:[a-z0-9._-]+@sha256:[0-9a-f]{64}", froms[0][0]),
          f"one base, pinned by digest: {froms}")
    args = [i.split(None, 1)[1] for w, i in ins if w == "ARG"]
    check(any(re.fullmatch(r"SNAPSHOT=\d{8}T\d{6}Z", a) for a in args), f"the snapshot's moment is written in the file: {args}")
    run = [i for w, i in ins if w == "RUN"][-1]
    sources = re.findall(r"\bdeb\s+(\S+)\s+(\S+)", run)
    check(sorted(sources) == [("http://snapshot.debian.org/archive/debian-security/$SNAPSHOT", "trixie-security"),
                              ("http://snapshot.debian.org/archive/debian/$SNAPSHOT", "trixie"),
                              ("http://snapshot.debian.org/archive/debian/$SNAPSHOT", "trixie-updates")],
          f"every package comes from the archive's snapshot at one moment: {sources}")
    check("rm -f /etc/apt/sources.list.d/* /etc/apt/sources.list" in run and "> /etc/apt/sources.list" in run,
          "the base's own sources are removed, and the snapshot's are the only ones")
    check("-o Acquire::Check-Valid-Until=false" in run, "apt has to take a snapshot's indexes, which are past their date")
    check(run.count("apt-get") == 2 and "--no-install-recommends" in run and not re.search(r"curl|wget|git clone|pip", run),
          "the packages come by apt alone, and only those asked for")


def main():
    global strict
    ap = argparse.ArgumentParser(description="The Actions gate's workflow and builder image file.")
    ap.add_argument("--strict", action="store_true",
                    help="a missing tool (sh, bash, git, flock, sha256sum) is a failure, not a skipped part: tools/check.sh's form")
    strict = ap.parse_args().strict
    if strict:
        missing = [t for t in ("sh", "bash", "git", "flock", "sha256sum") if not shutil.which(t)]
        check(not missing, f"with --strict every tool has to be here: no {', '.join(missing)}")
    tests = [test_shape, test_nothing_private, test_the_documents_name_one_gate, test_copied_steps_are_the_forges_text, test_no_earlier_result, test_the_mark,
             test_the_tag_and_the_registrys_answer, test_a_signal_to_the_tag_step_leaves_no_login,
             test_the_build_under_the_hosts_lock, test_the_dockerfile]
    for t in tests:
        t()
    for s in skipped:
        print("skipped:", s)
    if failures:
        print(f"test_gate: {len(failures)} of {count} checks FAILED")
        return 1
    print(f"test_gate: all {count} checks passed" + (f" ({len(skipped)} parts skipped)" if skipped else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
