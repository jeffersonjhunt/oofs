# The gate on the fleet's Actions runner: the runbook

This repository can run its gate as a job on the fleet's Actions runner: `tools/check.sh` on a fresh clone of
the dispatched commit, in the builder image this folder's Dockerfile describes, under the build host's gate lock.
The files were written by the sdlc skill's `forge.py gate init` (gate scaffold 4).

**This repository's instructions file (`AGENTS.md`) names the runner as its gate of record** (since 2026-12-27):
a run of the default command here is the gate. "Moving the gate of record", below, is how that was done.

Addresses and names are not written here: they are "the registry" and "the build host", and the fleet's
environment sheet has the values.

## What is here

| File | What |
|---|---|
| `tools/builder/Dockerfile` | the builder image: what the gate's command and the workflow's own steps need, nothing else. It began as the scaffold's starter and holds what `tools/check.sh` needs: add a new need there |
| `.gitea/workflows/gate.yaml` | the workflow: on request only, two jobs, no `uses:`. The scaffold's text; not edited by hand |
| `tests/test_gate.py` | holds the workflow to the scaffold's text, and the Dockerfile and this page to naming no internal address. Run it with the project's other tests. The workflow's second line names it: if it moves, that line moves with it |

- **`image`** runs in the fleet's tools image, with the build host's Docker socket (root on that host). It
  makes a tag from what the image is built from (the Dockerfile's SHA-256 when that is the Dockerfile alone;
  "What the image is built from", below), logs in to the registry with the push login and asks for
  `ci/oofs-builder:<tag>` by pulling it. Only when the registry has none, it builds the image, on the
  registry's copy of its base, under the build host's gate lock, and pushes it.
- **`gate`** runs in that image, with no volume of its own: nothing is kept from one run to the next. The one
  thing of the host it can be given is the Docker socket, and only when the project asked for it (`gate init
  --docker`; "Docker in the gate job", below): without that it has no socket and no volume at all. A fresh
  clone of exactly the dispatched commit; the wait for the build host's gate lock in the lock's own queue (30
  minutes at most); the command; and the mark `gate` on the commit, only for the default command (with or
  without args, below) and only when it ran to its end. Its container carries the six `gate.*` labels, which say on
  a build host whose job it is.

**Whoever can push a branch here and dispatch a run decides what the two jobs do on that branch:** the workflow
is read at the dispatched ref. In the `image` job that is the build host's Docker socket and the registry's push
login. A mark on a branch that changes the workflow or its test is read together with that change.

**As these files were written:** image files: none; the gate job's Docker socket: yes;
the gate job's time limit: 90 minutes. The workflow is what holds; `forge.py gate init --check` reads it.

## Who can do what with this workflow (accepted)

This comes with the agreed design and is not something this file can close. It is written here so that nobody has
to find it out:

- **The workflow is read at the dispatched ref.** Whoever can push a branch to this repository and dispatch a run
  decides what the two jobs do on that branch. Now that the mark is the gate's record, that includes what puts
  the mark there: a mark on a branch that changes the workflow or `tests/test_gate.py` is read together with
  that change.
- In the `image` job that is **the build host's Docker socket** (root on the host) **and the push login** for the
  registry's project `ci`: the job logs in with it in a Docker config folder of its own, pulls the builder image
  by its tag, and only when the registry has none builds it on the registry's copy of the base and pushes it.
- In the `gate` job it is the job's own token, which is enough to **post a mark** on a commit of this repository
  (runs 11 and 12 did). The `gate` job has **the build host's Docker socket** again (root on the host), for the
  FUSE check (`gate init --docker`; oofs issue 21): `tools/fuse-check.sh` builds its own image there and runs its
  one container (`--rm`, `--network none`, `/dev/fuse`, `SYS_ADMIN`) **without AppArmor**
  (`--security-opt apparmor=unconfined`), as the hosts' default profile denies mount. The container is named and
  labelled `oofs-fuse-check`, removed by the script's trap when it is stopped, and bounded at 80 minutes inside, so
  a job cut off at 90 leaves nothing running on the host (oofs issue 25).

What could be avoided is: the image is found by **the Dockerfile's whole SHA-256** as its tag (64 hex digits; no
other file goes into the image, so the tag is that file's alone), so no other file's image can share the tag by a
shortened hash.

Two follow-ups for the registry's owners, **not done here**:

1. **A rule that a tag in `ci` cannot be overwritten.** Until then, whoever holds the push login can replace the
   image behind a tag, and a later gate would run in it.
2. **A copy of the Debian base in `ci`,** so that a build does not need Docker Hub. Since gate scaffold 3 (oofs
   issue 19) the build takes the base from the registry's `ci` only, with no fall-back to Docker Hub ("What the
   image is built from", below), and the builds of runs 99 and 103 found it there: what is left is the
   registry's owners keeping it there.

## The six settings

Two variables and four secrets, read by the workflow by name. **Four are the organization's, set once by an
owner; two are this repository's** (the owner, 2026-12-28):

| Setting | Kind | Set where | What it holds |
|---|---|---|---|
| `CI_REGISTRY` | variable | the organization, once | the registry as docker names it: host and port, no scheme, no path, no slash at the end |
| `CI_TOOLS_IMAGE` | variable | the organization, once | the full reference of the image the `image` job runs in, best with its digest |
| `CI_PULL_USER` | secret | the organization, once | the name of the registry account that may only pull from the project `ci` |
| `CI_PULL_TOKEN` | secret | the organization, once | that account's secret |
| `CI_PUSH_USER` | secret | **this repository** | the name of the registry account that may pull and push in `ci` |
| `CI_PUSH_TOKEN` | secret | **this repository** | that account's secret |

- **Why the push pair is not the organization's.** An organization's secret goes to every job of every
  repository of that owner, so whoever can push a workflow file to any of them can read it. An image's tag is
  only its Dockerfile's hash: whoever holds a push login could write a tag first, and a later gate would run in
  that image. So the push pair is set only on a repository that builds a builder image, as this one does.
- **A builder image's tag can be replaced.** In `ci`, a repository named `*-builder`, as this one's is, is the
  replaceable and pruned kind: a tag can be pushed again, and old tags are pruned. Only the hand-pushed images
  there (the tools image, a base) are written once. So a tag says which Dockerfile, not who pushed the image.
- **A repository's value overrides the organization's** of the same name. So a value set here by mistake hides
  the shared one: set only the push pair here.
- The agents' accounts are refused in both places: setting them is the owner's, or an agent's through the
  secrets procedure on the owner's word. Look before asking: when another project of the organization already
  gates on the runner, the four shared ones are there, and only the push pair is to set.
- `GITEA_TOKEN` is not one to set: the forge gives each job its own.

**The tools image** is the fleet's, not this repository's. It needs `sh` with `sha256sum`, `cut`, `mktemp`, `tr`,
`head`, `date`, `sed`, `mkdir`, `cp`, `dirname`; `git` with HTTPS; the `docker` command able to `login`, `pull`,
`build` and `push` through the host's socket (a build plugin in a system-wide plugin folder: the steps set
`DOCKER_CONFIG` to a folder of their own; the plugin is BuildKit's, which `--secret` and a build context of the
step's own folder need); `flock` with `-w`; and a user that may use the socket. It must be on every build host
or pullable with the pull login.

## This project's tools go in this project's Dockerfile

**A tool the gate's command needs is added to `tools/builder/Dockerfile`, by a pull request here.** Nothing is added to
a build host or to a shared image for one project's needs, and such a need is not filed
against the fleet's repository: it is met in this file (the owner, 2026-12-28).

**Everything the gate needs is in this image, and a job gets what it asks for.** Three layers: the mirrored
Debian base; this builder image (tools, toolchains, browsers, fixtures); the gate job, which runs in it.

**An outside download is pinned and made when the image is built, not in each run:** a version, a commit or a
checksum the Dockerfile checks. No source is banned. What a job fetches at run time is the repository, its
siblings from the forge, and files from the owner's assets site checked by checksum. A new URL or dotted name in
the Dockerfile fails `tests/test_gate.py` until someone has looked at it and put it in that file's `URLS_HERE` or
`SAYABLE_HERE`.

**The base comes from the registry's own copy.** The Dockerfile's `ARG BASE=` line holds the public reference by
digest; the workflow's build gives `<the registry>/ci/<that text>` as `BASE`. There is no fall-back to Docker
Hub: when the base is not in `ci`, the build fails with the registry's words (`not found`). A base gets into `ci`
by the forge repository's `mirror-image.sh --base <the text after ARG BASE=>`, run by the CI coordinator: ask
for it, by that text, before the first run and before a pull request that moves the base to a new digest.

## What the image is built from

The image's tag is made from everything the build reads, so a change to any of it is a new tag and one build,
and nothing else can reach the image.

- **The Dockerfile alone** (no `--image-file`, no `GATE_DATA`): the tag is the file's SHA-256 and the build has
  no context, exactly as in gate scaffold 2. A repository that moved from scaffold 2 without a new option keeps
  its tag, and nothing is rebuilt.
- **Files of the repository** (a lock file, a pin file, a list of checksums): `forge.py gate init --image-file
  PATH`, once for each. They are the build's whole context, under their own paths (`COPY <path> ...` in the
  Dockerfile), and nothing else of the repository is. The tag covers the Dockerfile and each of them. A file
  that is named and is not in the dispatched commit stops the `image` job before anything is asked or built,
  and so does one that is a link or is under a folder that is a link (a link can lead out of the checkout, to
  a file of the job's own): `gate init` and `tests/test_gate.py` refuse it too. To
  add or drop one later, the workflow is written again (as in "Moving to a newer scaffold", below, with the
  option added to the line `--check` prints).
- **Private data** (a ROM, a licensed fixture; **never a secret**: those stay in the sealed store) comes from
  the private bucket with a read-only key, in the image's build, and is baked into this image. Three more
  settings, on this repository, set by the owner; a repository with none of them builds as above:

  | Setting | Kind | What it holds |
  |---|---|---|
  | `GATE_DATA` | variable | where the data is, as this project's Dockerfile reads it. It names the bucket, an internal address, so it is in no file of the repository. The runner prints a step's variables in the job's log, which is internal to the forge; a project that wants it hidden has no option for that today |
  | `CI_DATA_KEY_ID` | secret | the id of a key that may only read that data |
  | `CI_DATA_KEY` | secret | that key's secret |

  - **`GATE_DATA` is the switch.** Unset, none of the three reaches the build. Set with either secret
    missing, the build is refused before anything is built.
  - **The build is given the three as BuildKit secrets, never as build arguments:** they are files under
    `/run/secrets/` for the one `RUN` that mounts them, and are in no layer, not in `docker history` and in
    no argument of a command. The Dockerfile does the fetch itself, with a client it installed (pinned):

        RUN --mount=type=secret,id=CI_DATA_KEY_ID --mount=type=secret,id=CI_DATA_KEY --mount=type=secret,id=GATE_DATA \
            <the fetch, reading the three files> > /dev/null 2>&1 || { echo "data: the fetch failed"; exit 1; }

  - **The fetch is quiet: no key reaches the log.** Its output goes nowhere, no `set -x`, and a
    failure says one plain line. The three are never an `ARG` or an `ENV` (`tests/test_gate.py` holds that), never
    echoed, and never written to a file that stays in the image. A key is given to the client through the
    `RUN`'s environment or a file under `/run/secrets`, not as an argument. Check what was fetched against
    checksums the repository holds (an image file).
  - **A build with `GATE_DATA` is made with `--no-cache`.** Docker does not count a secret's content when
    it asks whether it already has a step's result, so on a build host that built the earlier tag, the fetch
    of a changed `GATE_DATA` would come from the cache and the old data would be pushed under the new tag.
    Every such build fetches again, and takes the time of a whole build; a build without `GATE_DATA` uses
    the cache as before.
  - **The tag covers `GATE_DATA`'s text** (its SHA-256). **New data under the same
    text is not seen:** the registry has the tag, and nothing is built. So the text carries a version word,
    and new data means the text is changed.
  - The data is then in the image, in the registry's project `ci`, for whoever may pull there.

## Docker in the gate job

**A job that needs Docker asks for it:** `forge.py gate init --docker` writes the socket's two lines into the
gate job (off by default; this repository: yes). The runner gives the socket only to a workflow that
names it.

- It is the build host's Docker, and root on that host: containers the command starts are the host's, beside
  the job's, and are the command's to remove.
- **The `docker` command is this image's to bring:** install it in the Dockerfile.
- **A bind mount resolves on the build host, not in the job.** `-v "$PWD:/work"` names a path of the job's
  container, which the host does not have: the container gets an empty folder. Give files to a container by
  `docker cp`, on its input, in an image built from them (`docker build` sends its context from the job), or
  in a named volume.
- The job still runs with `privileged: false`, and the runner allows a workflow no other volume of the host.

## The gate job's time limit

`forge.py gate init --timeout MINUTES` sets the gate job's `timeout-minutes`: 90 by default (this repository:
90), 180 at most.

- The wait for the build host's gate lock, up to 30 minutes, is inside it: with 90, the command has an hour
  after a full wait.
- **The runner's own limit for a job is 3 hours** (its default; the runner's configuration sets no other), and
  it stops a job there whatever the workflow says. So more than 180 is refused.
- **A gate over 90 minutes is better split into runs by `--args`** than given more time (the owner, 2026-12-28:
  "I would hope we could get testing into chunks not longer than 90 minutes"): each run names its part, each
  marks the commit and says its words, and a failure costs one part. A release takes eight such runs, one after
  another (oofs issue 25): `--args "fuse --long"`, cc65's build on the volume as `--args "fuse cc65-lib1"` and
  `"fuse cc65-lib2"`, and fsx at length as `--args "fuse fsx-small1"`, `"fuse fsx-small2"`, `"fuse fsx-flush"`,
  `"fuse fsx-big"` and `"fuse fsx-direct"`.
- The `image` job has 60 minutes: up to 30 for the lock, the rest for a build.

## The first run

1. **The Dockerfile holds what the command needs.** Add the packages, and try the command in the image on your
   own machine if you can build it there (the file builds as it is, from the public base).
2. **The base is in the registry's `ci`** (above), the four shared settings are the organization's, and the
   push pair is on this repository.
3. **The files are on a branch and pushed.** A run reads the workflow from the dispatched ref, so the first
   run can be on the branch of the pull request that adds these files: the workflow need not be on the default
   branch to be dispatched through the API, which is what `forge.py gate start` uses. (Read in Gitea's source;
   and seen on this forge with a workflow that differed between a branch and the default branch, the forge
   repository's Actions run 30. Only the web page's list of workflows to start by hand comes from the default
   branch.)
4. **Start it,** with the sdlc skill's `forge.py`, from a worktree at the commit to run:

       forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)"    # prints the run
       forge.py gate wait oofs <run> --limit 1500        # 0 passed, 1 ended and did not pass, 4 still going
       forge.py gate show oofs <run> --tail 80           # the run, its jobs and steps, the log's lines

   - The first run finds no image: the `image` job's log says `the registry gave no ci/oofs-builder:<tag>`,
     waits for the build host's lock, builds and pushes. A build fetches the base from the registry's `ci` and
     the packages from Debian's snapshot archive; a host that does not reach the archive fails the build.
   - Then the `gate` job: `gate: <sha> checked out`, the command's output, `gate: exit <n>`, and in the last
     step `commit status '<state>' posted`.
   - A run can wait many minutes before its command starts: for a free runner, and then for the host's lock
     while a step has the host quiet ("A quiet host for a timed step", below). When the wait for the lock runs
     out, nothing was run and there is no mark: start it again.
5. **Start it once more on the same commit:** `the registry has ci/oofs-builder:<tag> ... nothing is built`,
   and the `build` step is skipped. Any later change to the Dockerfile, a comment too, makes a new tag and one
   build; so does a change to an image file or to `GATE_DATA`'s text.
6. `forge.py gate start ... --cmd '<another command>'` is a try: it runs, and posts no mark.

## Naming what a run tests

**Whoever starts a run picks what it tests, as at a desk, and passes it:**

    forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)" --args '<words>'

- The words are put after the default command: the job runs `tools/check.sh <words>`. It is still a gate
  run: it marks the commit, and the mark's description ends in `, args: <words>` (cut to 140 characters in
  all), so a reader sees what was run. `gate show` and `gate wait` give the words as `args`.
- With no `--args` the command decides by itself: normally, everything.
- **The job cannot work out "what changed", and need not.** Its clone is one commit: no history, no
  `origin/main`, no other branch. Work that out in your worktree, where the history is, and pass the result.
- The words are letters, digits, `. _ - / , = : +` and spaces. Anything else is refused, by `gate start` before
  the dispatch and again by the job (a run can be started from the web page): nothing runs, and there is no
  mark. `--args` with `--cmd` is refused the same way: a command of its own holds its own words.
- **A job runs as root, in a clone that is nothing but that commit.** A test that leans on what surrounds a
  desk's clone (a remote, `origin/main`, another worktree, a user that is not root) fails there: make it
  stand on the commit alone, or have the command step down from root.

## A quiet host for a timed step

**An ordinary gate shares its build host with one other job** (gate scaffold 4): its command holds the host's
gate lock shared, and so does a second job's, where the host's runner takes two jobs at a time. So **a timed
step must ask for a quiet host.** A benchmark or a profile that ran beside another job gives a number that
looks like any other and means nothing.

- **The whole run:** `--quiet-host`, the workflow's input `quiet`:

      forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)" --cmd '<the bench>' --quiet-host

  The command holds the lock exclusive: it waits until no job holds it (30 minutes at most), and no other job
  starts on that host until it has ended. With the default command it is still the gate and marks the commit.
  **A quiet host is not the whole host:** the quiet run's own job is capped like any other (below).
- **One step inside a command:** `/gate/gate-quiet CMD [ARG...]`, a script the runner mounts into every job.
  **On a runner from before the shared lock, `/gate/gate-quiet` is not there** and the command fails with
  `not found` (`--quiet-host` works on such a runner: the step holds the lock exclusive, and says so):

      /gate/gate-quiet make bench

  It gives up the job's shared hold, takes the lock exclusive, runs CMD, takes the shared hold back, and exits
  with CMD's status. What it says goes to stderr, each line starting `gate-quiet:`.
  - **Outside a gate job it refuses** (exit 2) and runs nothing: it never runs CMD without the lock. A command
    that also runs at a desk tests for `/gate/gate-quiet` first.
  - **Steps side by side in one job take turns** (`make -j`, a test runner's workers): the second waits for
    the first, and each has the host for the whole of its CMD.
  - Each wait is 30 minutes at most and comes out of the command's own time. A host that does not get quiet
    in that time: CMD is not run, exit 2.
- **Every job is capped at 12 cores and 14 GB**, a quiet one too, on a runner that has the shared lock (one
  from before it sets no cap). `nproc` in a job still says 24: a build that sizes itself by `nproc` starts 24
  workers for 12 cores' time, so give it at most 12 (`make -j12`).

## Moving the gate of record

A project's gate is what its instructions file says it is. Moving it here is the owner's decision, and one pull
request:

1. **One run here, on the pull request's final commit** (the default command, no `--cmd`), and it passes: the
   commit has the mark `gate`. A step that fails here and passes under the earlier gate is the finding: which
   step, in which image.
2. **The instructions file names the runner as the gate of record,** with how a run is started and followed
   (`forge.py gate start` and `gate wait`, and their exit codes), and that the mark `gate` on the commit is the
   record. There is no fallback: when the runner is out of reach, the gate waits for it, and the owner is
   told. Say there, too, what stays off the runner: a gate that needs a device or the screen, an Apple build.
   A measurement is a run with `--cmd`, which leaves no mark; a timed one adds `--quiet-host`.
3. **Both in the same pull request,** with the run quoted. The owner's merge is the decision.

**The way back** is the same line changed back to the earlier gate, by a pull request. The workflow can stay: its
runs are tries again.

## Keeping it level with the scaffold

`forge.py gate init --check`, in this repository, compares the workflow and its test with the installed sdlc
skill's scaffold and changes nothing: current (exit 0), behind (exit 1: a newer scaffold is installed), or
hand-edited (exit 3: the text differs from this version's, or one of this project's own values is one `gate init`
would not write). This project's own values are the default command, the Dockerfile's path, the image's name,
the test's path, the image files, the gate job's time limit and the Docker socket's two lines. The workflow's steps are the forge repository's and
are changed there first; a change arrives here as a new scaffold version, by a pull request that replaces the
workflow and the test. The Dockerfile and this page are the project's own from the first day.

**Moving to a newer scaffold** (`behind`): `gate init` never overwrites, so the two files are written in an
empty scratch repository and copied over. `--check` prints the `gate init` line with this repository's values:

    d=$(mktemp -d) && git init -q "$d" && (cd "$d" && <that line>)
    cp "$d/.gitea/workflows/gate.yaml" .gitea/workflows/gate.yaml && cp "$d/tests/test_gate.py" tests/test_gate.py
    git diff tests/test_gate.py      # put the lines of "this project's own" back, then: forge.py gate init --check

One pull request, gated as any other. This page stays as it is: bring it level by hand where the new version
changed what it says (the scaffold's change log says what is new).

## Undoing it

1. the instructions file's gate line goes back to the earlier gate (the owner's decision);
2. cancel any run (`forge.py gate cancel oofs <run>`);
3. remove the workflow by a pull request. That takes it off the web page's list; a branch that still has the
   file can still be dispatched through the API (the workflow is read from the dispatched ref) until the branch
   is gone or the push pair is;
4. the owner deletes this repository's push pair. The four shared settings are the organization's and stay;
5. the owner deletes the repository `ci/oofs-builder` in the registry; on each build host, `docker image rm`
   of its tags. Nothing else of this workflow is on a host.
