# Working here

The rules across the OOCS repositories are in the oocs repository's AGENTS.md. This is how testing goes here.

## How work is run

- This repository follows the rules across the OOCS repositories in the oocs repository's `AGENTS.md`, and the
  **sdlc skill** (code-monkeys, 1.14.0 or later) with these settings:

  <!-- sdlc:begin -->
  tracker: gitea
  release.model: train
  roles.coordinator: claude-coord
  roles.builder: claude-builder
  skill.min_version: 1.14.0
  setup.roles: coordinated
  setup.hub: oocs
  setup.model: none
  setup.accepted: 2026-12-25
  <!-- sdlc:end -->

  `setup.hub: oocs`: what OOCS is, how its work reaches the owner and what it uses of the machine are in the
  oocs repository's `AGENTS.md`, and are not repeated here.

- **Work is tracked on the OOCS project board in Gitea:** each piece of work is an issue in the repository whose
  code it changes, a long design is a page in the oocs wiki, and the owner's decisions are quoted on the issue.
  `main` is protected: the owner merges pull requests.
- **This repository keeps what belongs with the code:** the code and its tests, the README and CHANGELOG, the
  guides and references, the specs and frozen interfaces, and this file.
- New issues use the templates in `.gitea/ISSUE_TEMPLATE/`.

## Testing: in proportion to the change

The owner's rule: the testing effort is what limits how fast work moves, so size it to what the change can break.

- **While building:** the one test binary or script the change touches (`build/rel/btree`, `tests/test_tools.py`, ...).
- **A branch, once, at its end, the gate:** `tools/check.sh`, which is quick: 45 seconds on the fleet's runner
  when measured on 2026-12-27 (Actions run 12; 60 seconds from the dispatch to the mark, with the build host
  free). When the host is busy the wait for its lock comes on top, up to 30 minutes for a job. Reported, not
  pinned; `--long` has not been measured. Name `fuse` (`--args fuse`, below: `tools/fuse-check.sh`) only if
  `fuse/` changed, or what it calls in the library did. The everyday `fuse` run builds oofs on a volume, not cc65
  (oofs issue 23): cc65's build took about 63 minutes of run 117's 75, and runs only when named, in two halves, `cc65-lib1` and `cc65-lib2`.
  Part names after `fuse` (`--args "fuse fsx"`) run only those parts of the FUSE check; the mark records them.
  Inside its container the FUSE check is bounded at 80 minutes, so a job cut off at 90 leaves nothing running.
- **The gate is a run of the workflow's default command on the fleet's Actions runner,** and the commit's mark
  `gate` is its record (the owner, 2026-12-27; issue 17). A project's gate is what its instructions file says
  it is, and for this repository this line says it. The workflow is `.gitea/workflows/gate.yaml`; its default
  command is `tools/check.sh`, on a fresh clone of the commit, in this repository's builder image
  (`tools/builder/Dockerfile`), holding the build host's gate lock shared: a build host runs two jobs at
  once. It is driven with the sdlc skill's `forge.py` (1.14.0 or later, the least version this file asks for
  above). The workflow is the sdlc gate scaffold 4's text (`forge.py gate init --check` says whether it still
  is).
  - **Push the branch first:** the runner checks out the pushed commit, not the worktree. Then, from the
    worktree:

        forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)"    # prints the run
        forge.py gate wait oofs <run> --limit <seconds>

    No `--cmd`. `--sha` makes the tool read the run back and refuse one that is on another commit.
    `--args=--long` (with the `=`, as the word starts with a dash) puts `--long` after the default command: a
    gate run too, and the mark says so.
  - **`gate start` ends with:** 0, started, and on that commit. 1, nothing is left running: the forge refused
    the dispatch, or the run was on another commit and was cancelled. 2, nothing was started: not configured,
    or the forge was not reached. 3, a run was or may have been started and could not be confirmed: look at it
    (`forge.py gate show oofs <run>`, or the repository's page of runs) before starting another.
  - **`gate wait` ends with:** 0, the run ended and passed. 1, the run ended and did not pass (failed,
    cancelled, skipped, or ended with no conclusion). 4, the limit was reached and the run is still going: it is
    **not** cancelled, so do other work and come back with `gate wait` again; do not cancel a run for being
    slow to start, and do not poll in a loop of your own. 2, the run's state is not known (the forge refused,
    has no such run, or could not be read): that is not a failed gate, ask again. Only 0 and 1 are the gate's
    result.
  - **The record is the mark `gate` on the commit:** `success` or `failure`, with the command's exit status and
    the run's number. The job posts it only for the default command that ran to its end. There is no mark when
    the wait for the host's lock ran out (30 minutes; the run fails and nothing was run: start it again), when
    the checkout or the image job failed, or when the run was cancelled. A later run on the same commit
    replaces what the commit shows.
  - **A run with another command is a try and marks nothing** (`--cmd '<command>'`): its result is the run's
    own, in its log.
  - **There is no fallback:** when the runner is out of reach (the forge's Actions or the runner down, not a
    slow queue), the owner is told, and the branch waits.
  - **`tools/check.sh --long` runs on the runner** as a named run: `forge.py gate start oofs --ref <branch>
    --sha "$(git rev-parse HEAD)" --args=--long`. It needs nothing the builder image lacks, and its mark says
    `--long`. It has not been run on the runner yet, and not timed; a job's limit is 90 minutes.
  - **`tools/fuse-check.sh` runs on the runner** as the gate's word `fuse`: `forge.py gate start oofs --ref
    <branch> --sha "$(git rev-parse HEAD)" --args fuse` (`tools/check.sh fuse`: the quick check, then oofs-fuse's
    tests), and its mark says `fuse`. The job has the build host's Docker socket (`gate init --docker`), and the
    check's one container gets `/dev/fuse`, `SYS_ADMIN` and no AppArmor profile, whose default denies mount on
    the hosts (oofs issue 21; issue 19's runs 98 and 99 found the job itself cannot mount).
  - **The runbook is `tools/builder/README.md`:** the scaffold's, for the workflow's two jobs, the settings, the
    image, naming what a run tests, keeping level with the scaffold, and the undo.
  - `tests/test_gate.py` (part of `tools/check.sh`) holds the workflow to the scaffold's text, and the
    Dockerfile and the runbook to naming nothing private. A new scaffold comes with `forge.py gate init`, by
    what `gate init --check` prints, in one pull request.
  - A change to the Dockerfile, a comment too, makes a new image tag and one build on the next dispatch.
  - Nothing private goes in either file: this repository is mirrored publicly. The registry, the images and the
    logins come from the forge's variables and secrets.
- **A release, or a change to the on-disk format, the intent log or crash recovery:** `tools/check.sh --long` and
  the FUSE check at length, in **eight runs**, one after another, as one job's 90 minutes (the wait for the lock
  included) hold none of them together (oofs issue 25):
  - `--args "fuse --long"`: check.sh's long stage (the model, power cuts, 10 minutes of fuzzing), then every
    everyday part of the FUSE check;
  - `--args "fuse cc65-lib1"` and `--args "fuse cc65-lib2"`: the workloads with cc65's build on the volume in
    two halves, its compiler, utilities and half its libraries' targets, then the other half (the whole build in
    one run was 67 minutes' job in run 206, after 32 minutes' wait for the lock);
  - `--args "fuse fsx-small1"`, `--args "fuse fsx-small2"`, `--args "fuse fsx-flush"`, `--args "fuse fsx-big"`,
    `--args "fuse fsx-direct"`: fsx at a million operations a run, one run a part.
- **Content** (a doc line, a page's text, a plan): read your own diff, run the one check that reads it or none, push.
- **New tests** guard behaviour someone could plausibly break in real use. Nothing pins incidental figures (sizes,
  counts, timings).
- **No mutants, and no breaking the code on purpose to watch a test fail,** but where a test guards something that
  matters and it isn't plain from reading it that it can fail.
- **Two jobs share a build host** (gate scaffold 4): each holds its gate lock shared and is capped at 12 cores and
  14 GB. **A timed run asks for a quiet host:** `forge.py gate start oofs ... --cmd '<the bench>' --quiet-host`, or
  `/gate/gate-quiet` around the timed step (the runbook's "A quiet host for a timed step"). oofs has no timed run
  today: the FUSE check's and check.sh's seconds are reported, not compared.
- No check on main after a merge, if the branch's ran on that main.
