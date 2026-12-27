# The gate on the fleet's Actions runner: the runbook

**Nothing here has run on a build host yet** (2026-12-27). The files are in the repository and their own test
passes; the first dispatch is the coordinator's, on the owner's word, after the merge. Until the owner says
otherwise **`gate.sh --host` is the gate of record** ([AGENTS.md](../../AGENTS.md)): a mark this workflow puts on
a commit is a second opinion, to be compared with it.

This page lists, in order, what must exist before the first dispatch, then the checks with what each should show,
what is still to prove on a host, and the undo. When a step is done or a point is settled, correct this page in the
same pull request as the report.

Addresses and names are not written here: this repository is mirrored publicly. They are "the registry", "the
build host", `$FORGE` (the forge's web address) and `$OWNER` (the account that owns the repositories); the fleet's
environment sheet has the values.

## What is here

| File | What |
|---|---|
| [`Dockerfile`](Dockerfile) | the builder image: what `tools/check.sh` and the workflow's steps need, nothing else |
| [`../../.gitea/workflows/gate.yaml`](../../.gitea/workflows/gate.yaml) | the workflow: on request only, two jobs, no `uses:` |
| [`../../tests/test_gate.py`](../../tests/test_gate.py) | holds both files, and runs the workflow's steps against stand-ins; part of `tools/check.sh` |

**The workflow's two jobs:**

- **`image`** runs in the fleet's tools image, with the build host's Docker socket (root on that host: this job is
  the only place the workflow asks for it). It checks out the dispatched commit, makes the tag from the
  Dockerfile, and asks the registry for `ci/oofs-builder:<tag>` by pulling it.
  - The registry has it: the log says `image: the registry has ci/oofs-builder:<tag>, and it is on this host:
    nothing is built`, the `build` step is skipped, and the job has not waited for anything.
  - It has none: the `build` step takes the build host's gate lock (a build is load on the host), exactly as the
    gate step does, builds the image from the Dockerfile alone and pushes it.
- **`gate`** runs in that image, with no socket and with the cache volume `gate-oofs`. It checks out exactly the
  dispatched commit, waits for the build host's gate lock in the lock's own queue, runs the command, and puts the
  mark `gate` on the commit: only for the default command (`tools/check.sh`), and only when it ran to its end.

The steps `checkout` (in the image job), `gate` and `commit status`, and the script of the image job's `build`
step, are the forge repository's proven ones, byte for byte (forge: `.gitea/workflows/gate.yaml`; its runbook is
forge: `infra/forge/runner/README.md`). What they print, how the lock is waited for and which runs get a mark are
described there and are the same here. `tests/test_gate.py` fails when one of them is changed here.

## The builder image

- **What is in it:** Debian 13 (the slim base), gcc 14 with the address and undefined sanitizers' libraries, the
  C library's headers, make, binutils, python3, git, CA certificates; from the base, sh, bash, coreutils and
  util-linux's `flock` (which has `-w`). No FUSE, no Docker. 161 packages; about 146 MB to pull and 600 MB on disk
  when it was built once on an arm64 machine (reported, not held by any test).
- **Its tag** is the first 12 hex digits of the Dockerfile's SHA-256. The file alone, not the folder: the image is
  built from the file on docker's input, with no build context, so nothing else can reach the image, and this page
  can change without a rebuild. Any change to the Dockerfile, a comment too, makes a new tag and one build. The
  Dockerfile therefore cannot `COPY` or `ADD` (the test holds that); if it ever must, the tag has to cover what it
  copies.
- **How far it is pinned:** the base by digest; every Debian package by the archive's state at one moment
  (`snapshot.debian.org` at the Dockerfile's `SNAPSHOT`), which fixes each version, the dependencies included.
  Debian's own archive cannot do that: it drops a version when a newer one comes. What is not pinned is the
  snapshot service being reachable: without it a build fails, it never falls back to other packages. The file
  has been built once: whether a second build gives the same layer digest was not tried. The claim is the same
  packages, not the same bytes.
- **The tag does not say an architecture.** All the build hosts are one architecture today. A host of another one
  would find the tag in the registry and pull an image it cannot run.
- **The registry keeps the three most recently pushed tags of a repository** (the forge's rule for the project
  `ci`). An older tag can be gone when an old branch is gated again: the image job then builds it again, by itself.

## What the gate job keeps between runs, and what it does not

- **Kept: the clone**, in the volume `gate-oofs` on each build host (one volume a host). A run fetches the one
  dispatched commit into it. The checkout's log says `the clone in the cache volume is reused`, or `the cache
  volume had no clone: a new one`.
- **Not kept: the build output.** The checkout ends with `git clean -fdx`, which removes the ignored `build/` too,
  so every gate builds from nothing. This is on purpose, and it is the one place the workflow does less than its
  issue asked. A kept `build/` can pass a gate that a clean build fails, because the Makefile's dependencies do
  not cover:
  - a changed `Makefile`: no object depends on it, so new flags or warnings would not rebuild anything;
  - a changed compiler (a new builder image): the same;
  - a deleted source file: its object stays in `build/`, and in the library's archive, which is only made again
    when a remaining object is newer. A call to the deleted code would still link;
  - a run killed while the compiler was writing leaves a half-written object that is newer than its source: every
    later gate would then fail at the link, until someone deleted the volume.
- **What that costs:** the build, both variants, took 11 seconds in this image on a 16-core arm64 machine
  (2026-12-27, once; not measured on a build host). A second `make` with nothing changed took under a second, so
  11 seconds a gate is the whole saving given up.
- **To keep the build output later,** the Makefile has to close those holes first (objects that depend on the
  Makefile and on the compiler's identity, generated header dependencies, archives made from the list of sources
  that exist, and a way to tell a finished build from a killed one). Then the checkout's last clean becomes
  `git clean -fd`. That is a change to the Makefile, with its own issue; it is not decided here.
- `gate.sh --host` does keep the host's `build/` between runs (it leaves build folders out of its copy and never
  deletes them there), so it has the same holes today. A difference between the two gates on the same
  commit is worth reading with that in mind.

## What the tools image must contain

The image job's image (`CI_TOOLS_IMAGE`) is the fleet's, not this repository's. It needs:

- `sh`, and the usual small tools the steps call: `sha256sum`, `cut`, `mktemp`, `tr`, `head`, `date`, `rm`;
- `git`, with HTTPS (the checkout);
- the `docker` command, able to `login`, `pull`, `build` and `push` through the host's socket. **If it builds
  with the buildx plugin, the plugin has to be in one of docker's system-wide plugin folders**, not in the
  user's Docker config folder: the steps set `DOCKER_CONFIG` to a folder of their own, and a plugin kept in the
  user's folder is then not found;
- `flock` with `-w` (util-linux's). With busybox's the build still works but waits for the lock by tries, which a
  queue of `gate.sh` runs can starve (the log says which wait is in use);
- a user that may use the Docker socket the runner mounts (root, or the socket's group).

It needs no Python, no compiler and no Node. The runner gives every job the host's CA bundle, so the image needs no
certificates of its own.

## Before the first dispatch, in order

1. **The runner is deployed and idle** (the forge's step, done on 2026-12-27 according to the forge's runbook; it
   was not looked at for this page). It must have the label `build`, allow the volumes `gate-*` and
   `/var/run/docker.sock`, and mount the build host's gate lock at `/gate` and the host's CA bundle into every job.
2. **The registry has the project `ci`, a pull account and a push account for it** (the forge's steps 1 and 2,
   done the same day, again according to its runbook). The push account needs pull and push on `ci`; the pull
   account, pull.
3. **The tools image is in the registry** (or on every build host), with what the section above lists, and the pull
   account can read it. *Needs the owner's word if an image has to be pushed.*
4. **Two variables**, on this repository or on the owner's account (*the owner's to set: the agents' accounts are
   refused there*):

   | Variable | What it holds |
   |---|---|
   | `CI_REGISTRY` | the registry as docker names it: host and port, no scheme, no path, no slash at the end |
   | `CI_TOOLS_IMAGE` | the full reference of the tools image, best with its digest |

5. **Four secrets**, in the same place (*the owner's to set, or an agent through the secrets procedure on the
   owner's word*):

   | Secret | What it holds |
   |---|---|
   | `CI_PULL_USER` | the name of the registry account that may only pull from `ci` |
   | `CI_PULL_TOKEN` | that account's secret |
   | `CI_PUSH_USER` | the name of the registry account that may pull and push in `ci` |
   | `CI_PUSH_TOKEN` | that account's secret |

   `GITEA_TOKEN` is not one to set: the forge gives each job its own.
   - The pull login is used by the runner, to fetch the two jobs' images (`container.credentials`).
   - The push login is used only inside the image job's two steps, in a Docker config folder made for the step and
     removed when it ends. The secret reaches `docker login` on its input. The account's *name* is an argument of
     that one command, inside the job's container.
6. **The build host reaches Debian's snapshot archive** over HTTP. Only a build needs it.
7. **This workflow is on `main`**: the pull request is merged. Nothing runs because of a merge.
8. **The dispatch.** *Needs the owner's word for the first one.* It marks the commit: say so beforehand.

       curl -sS -X POST -H "Authorization: token $TOKEN" -H 'Content-Type: application/json' \
         -d '{"ref": "main", "inputs": {"command": "tools/check.sh", "runner": "build"}}' \
         "$FORGE/api/v1/repos/$OWNER/oofs/actions/workflows/gate.yaml/dispatches?return_run_details=true"

   It answers with a `workflow_run_id`. `GET .../actions/runs/<id>` shows `status` and `conclusion`,
   `GET .../actions/runs/<id>/jobs` the two jobs, `GET .../actions/jobs/<job id>/logs` a job's log.
   `POST .../actions/runs/<id>/cancel` stops a run.

## The checks

Each is a dispatch as in step 8, then a look at the two jobs' logs.

| # | Check | How | It should show |
|---|---|---|---|
| 1 | the first run builds the image and gates | the default command, on a commit of `main` | job `image`: `image: the registry gave no ci/oofs-builder:<tag> (docker's words are above)`, then in `build` the lock lines, docker's build and `image: ci/oofs-builder:<tag> was built and pushed`, `gate: exit 0`. Job `gate`: `the cache volume had no clone: a new one`, `gate: <sha> checked out`, check.sh's steps, `check.sh: all passed in <n>s`, `gate: exit 0`, and in the last step either `commit status 'success' posted` or `REFUSED ... (HTTP 403)`. Write down which |
| 2 | the same commit gated both ways gives the same result | from a worktree at that commit: `gate.sh --host any LOG tools/check.sh`; and check 1's run, or a new dispatch for that commit's branch | both end with `check.sh: all passed in <n>s` and exit 0 (LOG's `exit 0`, the job's `gate: exit 0`), with the same steps passing. The seconds differ, and the table of object sizes may differ: the two run in different images with different compilers. If one fails where the other passes, that is the finding: the step that failed, in which image |
| 3 | a second run reuses the image and the clone | dispatch the same commit again | job `image`: `the registry has ci/oofs-builder:<tag>, and it is on this host: nothing is built`; the `build` step is skipped; the job did not wait for the lock. Job `gate`: `the clone in the cache volume is reused`. The build runs again from nothing: that is intended (above) |
| 4 | a changed Dockerfile makes a new tag and one build | on a branch, add a comment line to the Dockerfile and push; dispatch with `"ref": "<branch>"`; then dispatch it again | first: a tag that differs from check 1's, and one build; second: `nothing is built`. The registry now has two tags. Then `main` again: its tag, nothing built |
| 5 | a cancel during the build leaves no login behind | before: `sha256sum ~/.docker/config.json` on the build host. On a branch change the Dockerfile again, dispatch, and cancel while `build` runs | a minute later on the host: no job container in `docker ps -a` (the login was in a folder inside it, and went with it); the host's `~/.docker/config.json` has the same checksum; the gate lock is free (`flock -n <the gate folder>/gate.lock true` succeeds) once the build's last process has ended. The holder's record may still hold the job's line: nobody has it locked, so `gate.sh` ignores it. The commit has no mark. A dispatch afterwards builds the image |
| 6 | a try puts no mark | `command`: `git --version` | `gate: exit 0`, and in the last step `NO mark ...: the command was not the workflow's default` |
| 7 | the job and a `gate.sh --host` run exclude each other | the forge's check 8, with this repository's dispatch | as there: the job waits, names the holder, says `the wait is in the lock's own queue (flock -w)`, and runs after it |

## To prove on a host

The forge's own list (forge: `infra/forge/runner/README.md`, "To prove at deploy") holds for the steps taken from
it: among them that the job's token may post a commit status, what `job.status` is in the last step, and that a
dispatch for a branch reads the workflow at that branch. These are this workflow's own; no documentation read so
far settles them, and the files rely on each. The first runs show them.

1. **An output of one job in the next job's `container.image`** (`needs.image.outputs.tag`). If it comes out
   empty, the gate job's image ends in a bare `:` and the job fails at its pull: nothing runs and no mark is put.
2. **`$GITHUB_OUTPUT`** is set in a step, and what a step writes there is `steps.tag.outputs.*`, in a later
   step's `if:` and in the job's `outputs`.
3. **The `build` step's `if:`** (`steps.tag.outputs.build == 'true'`) skips it when the registry has the image.
   If it were always true, check 3 would show a wait for the lock and a (cached) build; if never, check 1's gate
   job would fail at its pull.
4. **The runner pulls a private image with `container.credentials`** filled from secrets: the tools image, and
   the builder image on a host other than the one the image job ran on. On one host the image job's own pull or
   build leaves the builder image there, and the runner uses an image that is on the host without a pull (the
   forge settled that). So with one runner only the tools image depends on this; pull it on the host beforehand
   if the first run fails there.
5. **With two runners, the two jobs of a run may land on different hosts.** Nothing ties them. It works if 4
   holds.
6. **The named volume** `gate-oofs:/cache` is accepted (the runner allows `gate-*`), is made when missing, is
   writable by the job's user, and is still there after the job. The checkout refuses when `/cache` is missing.
7. **The Docker socket** is mounted when the workflow asks (`/var/run/docker.sock`), and the tools image's user
   may use it.
8. **The tools image** has what "What the tools image must contain" lists; the buildx point and `flock -w` are
   the two that fail quietly on a workstation and loudly here.
9. **What `docker pull` says** for a tag the registry does not have, and for a registry that cannot be reached.
   Both are taken as "none"; the second then fails at the push, after a build that was not needed.
10. **A cancel during `docker build`** stops the build in the host's daemon, and the lock is released when the
    last process ends (check 5).
11. **`needs:`**: the gate job does not start when the image job fails or is cancelled. Then there is no mark and
    no `NO mark` line either: the last step is the gate job's.
12. **The sanitizer build's tests run in a job's container.** They ran in this image under plain `docker run`
    (2026-12-27); the runner's container has no extra privileges either, so nothing different is expected.
13. **The concurrency group** holds a second dispatch for the same ref until both jobs of the first have ended.

## Undoing it

In this order:

1. cancel any run (`POST .../actions/runs/<id>/cancel`);
2. revert the pull request: without the workflow on `main` nothing can be dispatched;
3. the owner deletes the two variables and the four secrets, unless another repository's workflow uses them;
4. on each build host: `docker volume rm gate-oofs`, and `docker image rm` of the `ci/oofs-builder` tags there.
   Deleting only the volume costs the next run one clone, nothing more;
5. the owner deletes the repository `ci/oofs-builder` in the registry's portal.

A mark that a run put on a commit stays; a later run replaces what the commit shows. The gate lock's two files
are the fleet tool's and stay.
