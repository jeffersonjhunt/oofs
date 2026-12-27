#!/usr/bin/env python3
"""The gate on the fleet's Actions runner: .gitea/workflows/gate.yaml and tools/builder/Dockerfile.

Nothing here reaches a host, a Docker daemon, a registry or the forge. The workflow is read as text, and its steps
are run as the runner runs them (a POSIX sh, and bash), against temporary folders: a real lock, a real git
repository, a `docker` that only writes down what it was asked, and a local stand-in for the forge's API.

What is held:
- the workflow starts on request only, has its two inputs and no `uses:`, and names nothing private;
- the steps taken from the forge repository's proven workflow are that text, byte for byte;
- the mark on the commit: only for the default command that ran to its end;
- the image's tag is made from the Dockerfile's content and changes when it does; the image is built only when
  the registry has none, under the host's gate lock, and no login is left behind, also when a step fails;
- the gate job's checkout is exactly the dispatched commit, with nothing left of an earlier run's build.

    python3 -I tests/test_gate.py

Standard library only. It needs sh, bash, git and a flock (util-linux's); the parts that need one that is missing
are skipped and named.
"""

import hashlib
import http.server
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WF_PATH = os.path.join(ROOT, ".gitea", "workflows", "gate.yaml")
DOCKERFILE = os.path.join(ROOT, "tools", "builder", "Dockerfile")
RUNBOOK = os.path.join(ROOT, "tools", "builder", "README.md")
SOCKET = "/var/run/docker.sock"
# the two ways a runner starts a `run:` step
SHELLS = {"sh": ["sh", "-e", "-c"], "bash": ["bash", "--noprofile", "--norc", "-e", "-o", "pipefail", "-c"]}

# The proven steps' scripts, as SHA-256 of each `run:` text in the forge repository's .gitea/workflows/gate.yaml
# (its commit cf02376, the one that ran on a build host on 2026-12-27). That repository's own tests run these
# scripts against a held lock, a later waiter and the wait's limit; here they only have to be the same text. A
# change to one of them is made there first, proven there, and then copied here with its new value.
PROVEN = {
    "checkout": "7a52f1024e922fb2d3392ff5f91946048765d62cc41588cd1217a02f9913cc99",
    "gate": "2aaea2cbf351f541678d7e2adb548c402dfe18b9a666b4ed6818ccc7e0f2c701",
    "commit status": "e9055e87f9b179fe6ae37c3ee3c62e9a70b309045042b625c98c9a07c4087ff6",
}

failures = []
skipped = []
count = 0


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

# Dotted words the workflow says outside its expressions and outside the proven steps: files and settings, no host.
# A new dotted word fails this test until someone has looked at it and put it here.
SAYABLE = {"gate.sh", "check.sh", "gate.yaml", "agents.md", "readme.md", "docker.sock", "index.lock", "shallow.lock",
           "http.extraheader", "advice.detachedhead", "steps.tag.outputs.build", "ca-certificates.crt"}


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
                  re.findall(r"(?<![\w.-])[a-z0-9-]+(?:\.[a-z0-9-]+)+(?![\w-]|\.\w)", low) if m not in SAYABLE]
    return found


def test_nothing_private():
    mine = WF_TEXT
    for step in (IMAGE["checkout"], IMAGE["build"], GATE["gate"], GATE["commit status"]):
        mine = mine.replace("\n".join("          " + ln if ln else "" for ln in step["run"].split("\n")), "")
    check(len(mine) < len(WF_TEXT) - 6000, "the proven steps' text was not found in the file as the reader gave it")
    check(not private(mine), f"the workflow names something private: {private(mine)}")
    check(not private(WF_TEXT, dotted=False), f"the workflow names something private: {private(WF_TEXT, dotted=False)}")
    # the same check, with one made-up thing of each kind planted
    for planted in ("buildhost.example", "10.1.2.3", "registry.example:8443/ci/x", "reg:5000/x", "/home/someone/x",
                    "/Users/someone/x", "x://y"):
        check(private(mine + f"\n# see {planted} for it\n"), f"the check for private names misses {planted}")
    check(not private("at 12:00:00 UTC run tools/check.sh; see gate.yaml and ${{ vars.CI_REGISTRY }}/ci/x:${{ a.b }}"),
          "the check for private names takes a time, a file or an expression for one")
    # the image's file and the runbook: no address, no port, no home path; the one URL is Debian's public archive
    check(not private(read(DOCKERFILE), dotted=False, urls=("http://snapshot.debian.org/",)),
          f"the Dockerfile names something private: {private(read(DOCKERFILE), dotted=False)}")
    check(not private(read(RUNBOOK), dotted=False), f"the runbook names something private: {private(read(RUNBOOK), dotted=False)}")


# ---- the workflow's shape ----

def test_shape():
    check(set(WF["on"]) == {"workflow_dispatch"}, "the gate starts on request only")
    inputs = WF["on"]["workflow_dispatch"]["inputs"]
    check(set(inputs) == {"command", "runner"}, "the two inputs")
    check(DEFAULT_CMD == "tools/check.sh" and WF["env"]["GATE_DEFAULT_CMD"] == DEFAULT_CMD,
          "the mark is for the default command only: the input's default and GATE_DEFAULT_CMD are one text")
    check(inputs["runner"]["default"] == "build", "the runner input's default")
    check(WF["concurrency"]["group"] == "gate-${{ gitea.ref }}", "one gate at a time for a ref")
    check(WF["env"]["SOURCE_DATE_EPOCH"] == "1796385600", "the fleet's fixed test time, as gate.sh sets it")
    check("uses" not in set(walk(WF)), "no `uses:`: no action is fetched from anywhere")
    check(list(JOBS) == ["image", "gate"] and JOBS["gate"]["needs"] == "image", "two jobs, the gate after the image")
    check(all(j["runs-on"] == "${{ inputs.runner }}" for j in JOBS.values()), "both jobs run where the input says")

    img, gate = JOBS["image"]["container"], JOBS["gate"]["container"]
    check(img["image"] == "${{ vars.CI_TOOLS_IMAGE }}", "the image job runs in the tools image, from a variable")
    check(gate["image"] == "${{ vars.CI_REGISTRY }}/ci/oofs-builder:${{ needs.image.outputs.tag }}",
          "the gate job runs in the builder image of the tag the image job made")
    check(JOBS["image"]["outputs"] == {"tag": "${{ steps.tag.outputs.tag }}"} and IMAGE["tag"]["id"] == "tag",
          "the tag is the image job's output")
    pull = {"username": "${{ secrets.CI_PULL_USER }}", "password": "${{ secrets.CI_PULL_TOKEN }}"}
    check(img["credentials"] == pull and gate["credentials"] == pull, "both jobs' images are pulled with the pull login")
    check(img["volumes"] == [f"{SOCKET}:{SOCKET}"], "the image job asks for the host's Docker socket, and nothing else")
    check(gate["volumes"] == ["gate-oofs:/cache"] and WF_TEXT.count(SOCKET + ":") == 1,
          "the gate job has its cache volume and no Docker socket")
    check(set(img) == set(gate) == {"image", "credentials", "volumes"}, "no options: nothing privileged is asked for")

    check(list(IMAGE) == ["checkout", "tag", "build"] and list(GATE) == ["checkout", "gate", "commit status"], "the steps")
    check(IMAGE["build"]["if"] == "steps.tag.outputs.build == 'true'", "a build only when the registry has none")
    check(GATE["commit status"]["if"] == "always()", "the mark's step runs after a failed gate too")
    for name, step in (("image/build", IMAGE["build"]), ("gate/gate", GATE["gate"])):
        wait = int(step["env"]["GATE_WAIT"])
        check(wait == 1800 and step["env"]["GATE_POLL"] == "5", f"{name}: the wait for the lock is gate.sh's")
    check(int(JOBS["gate"]["timeout-minutes"]) * 60 >= 1800 + 3600, "after a full wait for the lock the command has an hour")
    check(int(JOBS["image"]["timeout-minutes"]) * 60 >= 1800 + 1800, "after a full wait the build has half an hour")

    # secrets: the job's token is not in the command's environment; the push login is in the image job only
    check("TOKEN" not in GATE["gate"]["env"], "the job's token is not in the gate command's environment")
    check(not [k for s in GATE.values() for k, v in s["env"].items() if "CI_PUSH" in v], "the gate job has no push login")
    secrets = set(re.findall(r"secrets\.(\w+)", WF_TEXT))
    check(secrets == {"CI_PULL_USER", "CI_PULL_TOKEN", "CI_PUSH_USER", "CI_PUSH_TOKEN", "GITEA_TOKEN"}, f"the secrets: {secrets}")
    check(set(re.findall(r"vars\.(\w+)", WF_TEXT)) == {"CI_REGISTRY", "CI_TOOLS_IMAGE"}, "the variables")
    check(set(re.findall(r"\$\{\{\s*(secrets\.[\w.]+)", "".join(s["run"] for j in (IMAGE, GATE) for s in j.values()))) == set(),
          "no secret is written into a script's text: each comes through the step's environment")


def test_proven_steps_are_the_forges_text():
    def sha(s):
        return hashlib.sha256(s.encode()).hexdigest()

    check(sha(IMAGE["checkout"]["run"]) == PROVEN["checkout"], "the image job's checkout is not the forge's proven text")
    check(sha(GATE["gate"]["run"]) == PROVEN["gate"], "the gate step is not the forge's proven text")
    check(IMAGE["build"]["run"] == GATE["gate"]["run"], "the build takes the host's lock by the gate step's own script")
    check(sha(GATE["commit status"]["run"]) == PROVEN["commit status"], "the mark's step is not the forge's proven text")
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
    missing = [t for t in tools if not shutil.which(t)]
    if missing:
        skipped.append(f"{sys._getframe(1).f_code.co_name}: no {', '.join(missing)} here")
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
        return hashlib.sha256(open(self.dockerfile, "rb").read()).hexdigest()[:12]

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


def git(cwd, *args):
    return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t.invalid", "-c", "init.defaultBranch=main",
                           "-c", "commit.gpgsign=false", *args],
                          cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def test_the_gate_jobs_checkout():
    """The clone is in the cache volume and is reused; after the step the tree is exactly the dispatched commit:
    nothing of an earlier commit, nothing untracked, and nothing of an earlier build."""
    if not have("bash", "git"):
        return
    script = GATE["checkout"]["run"]
    for shell in SHELLS:
        with tempfile.TemporaryDirectory() as t:
            origin, job, cache = (os.path.join(t, n) for n in ("origin", "job", "cache"))
            for d in (origin, job):
                os.mkdir(d)
            git(origin, "init", "-q")
            git(origin, "config", "uploadpack.allowAnySHA1InWant", "true")
            with open(os.path.join(origin, ".gitignore"), "w") as f:
                f.write("build/\n")
            for name, text in (("a.c", "one\n"), ("gone.c", "gone\n")):
                with open(os.path.join(origin, name), "w") as f:
                    f.write(text)
            git(origin, "add", "-A")
            git(origin, "commit", "-qm", "first")
            first = git(origin, "rev-parse", "HEAD")
            with open(os.path.join(origin, "a.c"), "w") as f:
                f.write("two\n")
            git(origin, "rm", "-q", "gone.c")
            git(origin, "commit", "-qam", "second")
            second = git(origin, "rev-parse", "HEAD")
            here = script.replace("/cache", cache)
            env = dict(REPO_URL=origin, TOKEN="job-token", GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_SYSTEM=os.devnull)
            clone = os.path.join(cache, "src")

            rc, out = run_step(shell, here, job, SHA=first, **env)
            check(rc == 2 and "no cache volume" in out and not os.path.exists(cache), f"checkout ({shell}) without the volume: {out}")
            os.mkdir(cache)
            rc, out = run_step(shell, here, job, SHA=first, **env)
            what = f"checkout ({shell}), the first run"
            check(rc == 0 and "a new one" in out and f"gate: {first} checked out" in out, f"{what}: {out}")
            check(os.path.realpath(os.path.join(job, "src")) == os.path.realpath(clone), f"{what}: src is the clone in the volume")
            check(read(os.path.join(clone, "a.c")) == "one\n" and os.path.exists(os.path.join(clone, "gone.c")), f"{what}: the commit's files")
            check("job-token" not in out + read(os.path.join(clone, ".git", "config")), f"{what}: the job's token was kept or printed")

            # what a run leaves behind: a build, a stray file, an edited file, and a lock file from a killed git
            os.mkdir(os.path.join(clone, "build"))
            for name, text in (("build/gone.o", "stale\n"), ("stray.txt", "x\n"), ("a.c", "edited\n"), (".git/index.lock", "")):
                with open(os.path.join(clone, name), "w") as f:
                    f.write(text)
            rc, out = run_step(shell, here, job, SHA=second, **env)
            what = f"checkout ({shell}), a later run on another commit"
            check(rc == 0 and "is reused" in out and f"gate: {second} checked out" in out, f"{what}: {out}")
            check(git(clone, "rev-parse", "HEAD") == second, f"{what}: HEAD is the dispatched commit")
            check(subprocess.run(["git", "symbolic-ref", "-q", "HEAD"], cwd=clone, capture_output=True).returncode != 0,
                  f"{what}: HEAD is detached")
            check(sorted(n for n in os.listdir(clone) if n != ".git") == [".gitignore", "a.c"] and read(os.path.join(clone, "a.c")) == "two\n",
                  f"{what}: the tree is the commit's and nothing else: {sorted(os.listdir(clone))}")

            rc, out = run_step(shell, here, job, SHA="0" * 40, **env)
            check(rc != 0 and "checked out" not in out, f"checkout ({shell}) of a commit the server does not have: {out}")


def test_the_dockerfile():
    text = read(DOCKERFILE)
    froms = re.findall(r"^FROM\s+(\S+)", text, re.M)
    check(len(froms) == 1 and re.fullmatch(r"[a-z0-9/._-]+:[a-z0-9._-]+@sha256:[0-9a-f]{64}", froms[0]), f"the base is pinned by digest: {froms}")
    check(not re.search(r"^\s*(COPY|ADD)\b", text, re.M),
          "the Dockerfile copies something in: the tag is made from this file alone and the build has no context")
    sources = set(re.findall(r"\bdeb\s+(\S+)", text))
    check(sources and all(s.startswith("http://snapshot.debian.org/archive/") and "$SNAPSHOT" in s for s in sources),
          f"every package comes from the archive's snapshot at one moment: {sources}")
    check(re.search(r"^ARG SNAPSHOT=\d{8}T\d{6}Z$", text, re.M) and "rm -f /etc/apt/sources.list.d/*" in text,
          "the snapshot's moment is written in the file, and the base's own sources are removed")


def main():
    tests = [test_shape, test_nothing_private, test_proven_steps_are_the_forges_text, test_the_mark,
             test_the_tag_and_the_registrys_answer, test_the_build_under_the_hosts_lock, test_the_gate_jobs_checkout,
             test_the_dockerfile]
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
