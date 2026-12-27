# The gate on the fleet's Actions runner: the runbook

**Nothing of this repository's has run on a build host yet** (2026-12-27). The files are in the repository and
their own test passes; the first dispatch is the coordinator's, on the owner's word, after the merge.

**A run of this workflow is a try, not this repository's gate.** A project's gate is what its instructions file
says it is, and [AGENTS.md](../../AGENTS.md) says: `gate.sh --host`. That stays so until the owner says otherwise
and AGENTS.md is changed. A mark this workflow puts on a commit is to be compared with the gate of record, and
does not stand for it.

This page lists, in order, what must exist before the first dispatch, then the checks with what each should show,
what is still to prove on a host, and the undo. When a step is done or a point is settled, correct this page in the
same pull request as the report.

Addresses and names are not written here: this repository is mirrored publicly. They are "the registry" and "the
build host"; the fleet's environment sheet has the values.

## What is here

| File | What |
|---|---|
| [`Dockerfile`](Dockerfile) | the builder image: what `tools/check.sh` and the workflow's steps need, nothing else |
| [`../../.gitea/workflows/gate.yaml`](../../.gitea/workflows/gate.yaml) | the workflow: on request only, two jobs, no `uses:` |
| [`../../tests/test_gate.py`](../../tests/test_gate.py) | holds both files and what this page may name, and runs the workflow's steps against stand-ins; part of `tools/check.sh` |

**The workflow's two jobs:**

- **`image`** runs in the fleet's tools image, with the build host's Docker socket (root on that host: this job is
  the only place the workflow asks for it). It checks out the dispatched commit, makes the tag from the
  Dockerfile, logs in to the registry with the push login, and asks for `ci/oofs-builder:<tag>` by pulling it.
  - The registry cannot be reached, or refuses the login: the step stops at the login. Nothing is asked and
    nothing is built.
  - The registry has the tag: the log says `image: the registry has ci/oofs-builder:<tag>, and it is on this host:
    nothing is built`, the `build` step is skipped, and the job has not waited for anything.
  - The pull fails after a good login: that is taken as "the registry has none", whatever the reason, and docker's
    own words are in the log. The `build` step then takes the build host's gate lock (a build is load on the
    host), exactly as the gate step does, builds the image from the Dockerfile alone and pushes it. If the pull
    failed for another reason than a missing tag, this is a build that was not needed, and its push says what is
    wrong.
- **`gate`** runs in that image, with no socket and no volume: nothing is kept from one run to the next. Its
  steps: remove any earlier `gate.result` from the job's folder; a fresh clone of exactly the dispatched commit;
  the wait for the build host's gate lock in the lock's own queue, then the command; and the mark `gate` on the
  commit, only for the default command (`tools/check.sh`) and only when it ran to its end.

## The copied steps

The gate job's `checkout`, `gate` and `commit status`, the image job's `checkout`, and the script of the image
job's `build` step are copies of the forge repository's workflow (forge: `.gitea/workflows/gate.yaml`, as last
changed in its commit `cf02376`).

- **What holds them:** `tests/test_gate.py` has the SHA-256 of each of those texts and fails when one differs. So
  an edit to a copied step here is caught. **It does not follow the forge:** when the forge's workflow changes,
  nothing here notices.
- **When the forge's workflow changes,** this copy is brought level by a pull request here that changes the texts
  and the test's hashes together. A change to one of these steps is made in the forge first, never only here.
- **What that text has done on a build host** (2026-12-27, the forge's runs 6 to 9; the record is forge issue 14):
  the checkout; the wait in the lock's queue behind other projects' `gate.sh` runs, and the lock got in its turn;
  the holder's record (a `gate.sh` run was refused, naming the job); the command run, with exit 0 and with exit 1;
  a cancel while the command ran, which left nothing behind; and the last step's `NO mark` paths.
- **Never yet run on a host: posting a mark** (a run of the default command). Whether the job's token may post one
  is not known.
- Nothing of this repository's own has run on a host: the two-job form, the image job's `tag` and `build`, the gate
  job's first step, the builder image.

## Who can do what with this workflow (accepted)

This comes with the agreed design and is not something this file can close. It is written here so that nobody has
to find it out:

- **The workflow is read at the dispatched ref.** Whoever can push a branch to this repository and dispatch a run
  decides what the two jobs do on that branch.
- In the `image` job that is **the build host's Docker socket** (root on the host) **and the push login** for the
  registry's project `ci`.
- In the `gate` job it is the job's own token, which is enough to **post a mark** on a commit of this repository,
  if the forge lets a job's token do that at all.
- The agents' accounts have the same reach on the build hosts today through the fleet's gate tool, which gives
  every run the host's Docker socket.

What could be avoided is: the image is found by **the Dockerfile's whole SHA-256** as its tag (64 hex digits), so
no other file's image can share the tag by a shortened hash.

Two follow-ups for the registry's owners, **not done here**:

1. **A rule that a tag in `ci` cannot be overwritten.** Until then, whoever holds the push login can replace the
   image behind a tag, and a later gate would run in it.
2. **A copy of the Debian base in `ci`,** so that a build does not need Docker Hub (below).

## The builder image

- **What is in it:** Debian 13 (the slim base), gcc 14 with the address and undefined sanitizers' libraries, the
  C library's headers, make, binutils, python3, git, CA certificates; from the base, sh, bash, coreutils and
  util-linux's `flock` (which has `-w`). No FUSE, no Docker. 161 packages; about 146 MB to pull and 600 MB on disk
  when it was built once on an arm64 machine (reported, not held by any test).
- **Its tag** is the Dockerfile's SHA-256, all 64 hex digits. The file alone, not the folder: the image is built
  from the file on docker's input, with no build context, so nothing else can reach the image, and this page can
  change without a rebuild. Any change to the Dockerfile, a comment too, makes a new tag and one build. The
  Dockerfile therefore has one `FROM` and no `COPY`, `ADD` or mount (the test holds that); if it ever must, the tag
  has to cover what comes in.
- **What a build fetches:** the base from Docker Hub, without a login, once for each build host and base digest;
  the packages from Debian's snapshot archive, over HTTP. A build host that does not have the base yet and cannot
  reach Docker Hub, or is over its limit for pulls without a login, fails the build.
- **How far it is pinned:** the base by digest; every Debian package by the archive's state at one moment (the
  Dockerfile's `SNAPSHOT`), which fixes each version, the dependencies included. Debian's own archive cannot do
  that: it drops a version when a newer one comes. What is not pinned is the two services being reachable: without
  one a build fails, it never falls back to other packages. The file has been built once: whether a second build
  gives the same layer digest was not tried. The claim is the same packages, not the same bytes.
- **The tag does not say an architecture.** All the build hosts are one architecture today. A host of another one
  would find the tag in the registry and pull an image it cannot run.
- **The registry keeps the three most recently pushed tags of a repository** (the forge's rule for the project
  `ci`). An older tag can be gone when an old branch is tried again: the image job then builds it again, by itself.

## Nothing is kept between runs

- Every run is a fresh clone and a build from nothing, as the forge's workflow is. There is no cache volume: a
  clone kept on the host would let one run change what a later run gates (the review of this workflow showed it,
  and the owner had it removed, 2026-12-27).
- What that costs: one shallow fetch of the commit, and the build. The build, both variants, took 11 seconds in
  this image on a 16-core arm64 machine (2026-12-27, once; not measured on a build host).
- `gate.sh --host` does keep the host's `build/` between runs (it leaves build folders out of its copy and never
  deletes them there). The Makefile's dependencies do not cover a changed `Makefile`, a changed compiler or a
  deleted source file, so a kept build can pass where a build from nothing fails. A difference between the two
  ways on the same commit is worth reading with that in mind.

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

1. **The runner is deployed** on the first build host, with the label `build` (done 2026-12-27; the record is
   forge issue 14). Its configuration allows a workflow to mount `/var/run/docker.sock`, and mounts the build
   host's gate lock at `/gate` and the host's CA bundle into every job (read in the forge's files, not looked at
   on the host for this page).
2. **The registry has the project `ci`, a pull account and a push account for it** (done the same day, the same
   record). The push account has pull and push on `ci`; the pull account, pull.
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
   - The push login is used only inside the image job's two steps, in a Docker config folder made for the step.
     The folder is removed when the step exits and when it is signalled; after a kill it goes with the job's
     container, which is where it is. The secret reaches `docker login` on its input. The account's *name* is an
     argument of that one command, inside the job's container.
6. **For a build, the build host reaches two public services:** Docker Hub, for the base (without a login; once
   for each host and base digest), and Debian's snapshot archive, over HTTP, for the packages. A run that finds
   the image in the registry needs neither.
7. **This workflow is on `main`**: the pull request is merged. Nothing runs because of a merge.
8. **The dispatch,** with the sdlc skill's `forge.py` (1.8.0 or later), from a worktree at the commit to run.
   *Needs the owner's word for the first one.* A run of the default command may mark the commit: say so beforehand.

       forge.py gate start oofs --ref main --sha "$(git rev-parse HEAD)"    # prints the run: its id, page, commit
       forge.py gate wait oofs <run> --limit 1500                           # 0 passed, 1 ended and did not pass, 4 still going
       forge.py gate show oofs <run> --tail 80                              # the run, its jobs and steps, the log's lines
       forge.py gate cancel oofs <run>

   - `--sha` makes the tool read the run back and refuse it when it is on another commit.
   - `--cmd '<command>'` is the workflow's `command` input: such a run is a try and posts no mark. `--runner
     build-1` names a host.
   - A run can sit for many minutes before its command starts (one gate at a time on a build host): give `wait`
     a limit and come back.

## The checks

Each is a run started as in step 8, then a look at the two jobs' logs (`gate show`, or the run's page).

**Read first: `tools/check.sh` fails on `main` on the x86 build hosts today** (oofs issue 14: one check in
`tests/log.c`, the same on every run, in a build from nothing). It passed in this image on an arm64 machine
(2026-12-27, `check.sh: all passed in 34s`); it has not run in this image on a build host. So until issue 14 is
closed, a run of the default command on a build host is expected to **fail at that check**, and "the same result
both ways" below means the same failing step. What the checks show about the image, the lock and the mark does
not depend on the command passing.

| # | Check | How | It should show |
|---|---|---|---|
| 1 | the first run builds the image and runs the command | the default command, on a commit of `main` | job `image`: `image: the registry gave no ci/oofs-builder:<tag> (docker's words are above)`, then in `build` the lock lines, docker's build and `image: ci/oofs-builder:<tag> was built and pushed`, `gate: exit 0`. Job `gate`: `gate: <sha> checked out`, check.sh's steps, then `gate: exit <n>` with check.sh's own status, and in the last step either `commit status '<state>' posted` or `REFUSED ... (HTTP 403)`. Write down which: it is the first time a mark is posted from a host |
| 2 | the same commit both ways gives the same result | from a worktree at that commit: `gate.sh --host any LOG tools/check.sh`; and check 1's run | the same last line from check.sh and the same status (LOG's `exit <n>`, the job's `gate: exit <n>`); when it fails, at the same step. The seconds differ, and the table of object sizes may differ: the two run in different images with different compilers. If one fails where the other passes, that is the finding: the step that failed, and in which image |
| 3 | a second run reuses the image | start a run on the same commit again | job `image`: `the registry has ci/oofs-builder:<tag>, and it is on this host: nothing is built`; the `build` step is skipped; the job did not wait for the lock. Job `gate` clones and builds again from nothing: that is intended |
| 4 | a changed Dockerfile makes a new tag and one build | on a branch, add a comment line to the Dockerfile and push; `gate start oofs --ref <branch> --sha ...`; then start it again | first: a tag that differs from check 1's, and one build; second: `nothing is built`. The registry now has two tags. Then `main` again: its tag, nothing built |
| 5 | a cancel during the build leaves no login behind | before: `sha256sum ~/.docker/config.json` on the build host. On a branch change the Dockerfile again, start a run, and `gate cancel` it while `build` runs | a minute later on the host: no job container in `docker ps -a` (the login was in a folder inside it, and went with it); the host's `~/.docker/config.json` has the same checksum; the gate lock is free (`flock -n <the gate folder>/gate.lock true` succeeds) once the build's last process has ended. The holder's record may still hold the job's line: nobody has it locked, so `gate.sh` ignores it. The commit has no mark. A run started afterwards builds the image |
| 6 | a try puts no mark | `--cmd 'git --version'` | `gate: exit 0`, and in the last step `NO mark ...: the command was not the workflow's default` |
| 7 | the job and a `gate.sh --host` run exclude each other | start `gate.sh --host <name> LOG sleep 120`, then a run with `--cmd 'git --version' --runner build-1`; then the other way round (`--cmd 'sleep 120'`, then `gate.sh --host <name> --wait 15 LOG true`) | the job's log: `waiting up to 1800s for this host's gate lock, held by <gate.sh's record>`, `the wait is in the lock's own queue (flock -w)`, `got this host's gate lock after <n>s`; the other way round, `gate.sh`'s LOG names the job and ends `exit 2` |

## To prove on a host

These are this workflow's own; nothing read so far settles them, and the files rely on each. The first runs show
them.

1. **The job's token may post a commit status,** and `job.status` in the last step is `success` or `failure`
   (check 1). Open for the forge's workflow too: no run of a default command has happened on a host.
2. **A run for a branch reads the workflow and the Dockerfile at that branch** (check 4).
3. **An output of one job in the next job's `container.image`** (`needs.image.outputs.tag`). If it comes out
   empty, the gate job's image ends in a bare `:` and the job fails at its pull: nothing runs and no mark is put.
4. **`$GITHUB_OUTPUT`** is set in a step, and what a step writes there is `steps.tag.outputs.tag` and
   `steps.tag.outputs.build`, in a later step's `if:` and in the job's `outputs`.
5. **The `build` step's `if:`** (`steps.tag.outputs.build == 'true'`) skips it when the registry has the image.
   If it were always true, check 3 would show a wait for the lock and a (cached) build; if never, check 1's gate
   job would fail at its pull.
6. **The runner pulls a private image with `container.credentials`** filled from secrets: the tools image, and
   the builder image on a host other than the one the image job ran on. On one host the image job's own pull or
   build leaves the builder image there, and the runner uses an image that is on the host without a pull (the
   forge's run 5 showed that). So with one runner only the tools image depends on this; pull it on the host
   beforehand if the first run fails there.
7. **With two runners, the two jobs of a run may land on different hosts.** Nothing ties them. It works if 6
   holds.
8. **The Docker socket** is mounted when the workflow asks (`/var/run/docker.sock`), and the tools image's user
   may use it.
9. **The tools image** has what "What the tools image must contain" lists; the buildx point and `flock -w` are
   the two that fail quietly on a workstation and loudly here.
10. **What `docker pull` says** for a tag the registry does not have. Any failed pull after a good login is taken
    as "none".
11. **A cancel during `docker build`** stops the build in the host's daemon, and the lock is released when the
    last process ends (check 5).
12. **`needs:`**: the gate job does not start when the image job fails or is cancelled. Then there is no mark and
    no `NO mark` line either: the last step is the gate job's.
13. **The sanitizer build's tests in a job's container on an x86 build host:** not yet run there.
14. **The concurrency group** holds a second run for the same ref until both jobs of the first have ended.
15. **Whether a runner ever reuses a job's folder.** The gate job's first step removes an earlier `gate.result`
    either way.

## Undoing it

In this order:

1. cancel any run (`forge.py gate cancel oofs <run>`);
2. revert the pull request: without the workflow on `main` nothing can be dispatched;
3. the owner deletes the two variables and the four secrets, unless another repository's workflow uses them;
4. on each build host: `docker image rm` of the `ci/oofs-builder` tags there. Nothing else of this workflow is on
   a host;
5. the owner deletes the repository `ci/oofs-builder` in the registry's portal.

A mark that a run put on a commit stays; a later run replaces what the commit shows. The gate lock's two files
are the fleet tool's and stay.
