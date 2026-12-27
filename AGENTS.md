# Working here

The rules across the OOCS repositories are in the oocs repository's AGENTS.md. This is how testing goes here.

## How work is run

- This repository follows the rules across the OOCS repositories in the oocs repository's `AGENTS.md`, and the
  **sdlc skill** (code-monkeys, 1.6.0 or later) with these settings:

  <!-- sdlc:begin -->
  tracker: gitea
  release.model: train
  roles.coordinator: claude-coord
  roles.builder: claude-builder
  skill.min_version: 1.6.0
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
  pinned; `--long` and `tools/fuse-check.sh` have not been measured. Add `tools/fuse-check.sh` only if `fuse/`
  changed, or what it calls in the library did.
- **The gate is a run of the workflow's default command on the fleet's Actions runner,** and the commit's mark
  `gate` is its record (the owner, 2026-12-27; issue 17). A project's gate is what its instructions file says
  it is, and for this repository this line says it. The workflow is `.gitea/workflows/gate.yaml`; its default
  command is `tools/check.sh`, on a fresh clone of the commit, in this repository's builder image
  (`tools/builder/Dockerfile`), under the build host's gate lock. It is driven with the sdlc skill's `forge.py`
  (1.8.0 or later, which is later than the least version this file asks for above).
  - **Push the branch first:** the runner checks out the pushed commit, not the worktree. Then, from the
    worktree:

        forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)"    # prints the run
        forge.py gate wait oofs <run> --limit <seconds>

    No `--cmd`. `--sha` makes the tool read the run back and refuse one that is on another commit.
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
  - **When the runner is out of reach** (the forge's Actions or the runner down, not a slow queue), the fallback
    is the fleet's gate tool, installed with the sdlc skills: `gate.sh --host any LOG tools/check.sh`, from the
    branch's worktree. It puts no mark on the commit: its record is LOG's last lines, quoted in the pull request
    with the reason the runner was not used. It runs in another image with another compiler and keeps the
    host's `build/` between runs, where the runner builds from nothing.
  - **`tools/check.sh --long` can run on the runner as the workflow stands,** as another `command` input:
    `forge.py gate start oofs --ref <branch> --sha "$(git rev-parse HEAD)" --cmd 'tools/check.sh --long'`. It
    needs nothing the builder image lacks. That run is a try: it marks nothing. So for a release the commit's
    mark `gate` says only that the default command passed, and what shows `--long` passed is that run: its
    number, `gate wait`'s 0 and the log's last line, quoted on the release's issue. It has not been run on the
    runner yet, and not timed (after a full wait for the lock the job leaves the command about an hour). `gate.sh --host any LOG tools/check.sh --long`
    does the same on the fallback's terms.
  - **`tools/fuse-check.sh` cannot run on the runner as the workflow stands.** It builds an image and starts a
    container with `/dev/fuse` and `CAP_SYS_ADMIN`; the gate job's container is the builder image, which has no
    Docker, and the job is given no Docker socket and no device. It stays on the fleet's gate tool, which gives
    a run the host's Docker: `gate.sh --host any LOG tools/fuse-check.sh`. No mark: LOG's last lines are its
    record.
  - **The runbook is `tools/builder/README.md`:** the workflow's two jobs, what has to exist for a run (done
    for the first build host), the checks with what each showed in the trial (issue 13: Actions runs 10 to 12),
    who can do what with the workflow, what is still to prove on a host, and the undo.
  - `tests/test_gate.py` (part of `tools/check.sh`) holds the workflow and the Dockerfile. The workflow's
    `checkout`, `gate` and `commit status` steps are copies of the forge repository's workflow, held equal to
    its text at one commit: the test catches an edit here, and does not follow the forge. A change to those
    steps is made in the forge first, then copied here with the test's hashes in one pull request.
  - A change to the Dockerfile, a comment too, makes a new image tag and one build on the next dispatch.
  - Nothing private goes in either file: this repository is mirrored publicly. The registry, the images and the
    logins come from the forge's variables and secrets.
- **A release, or a change to the on-disk format, the intent log or crash recovery:** `tools/check.sh --long` and
  `tools/fuse-check.sh` as well, each run as the gate's line above says.
- **Content** (a doc line, a page's text, a plan): read your own diff, run the one check that reads it or none, push.
- **New tests** guard behaviour someone could plausibly break in real use. Nothing pins incidental figures (sizes,
  counts, timings).
- **No mutants, and no breaking the code on purpose to watch a test fail,** but where a test guards something that
  matters and it isn't plain from reading it that it can fail.
- **One heavy check on a host at a time** (the host's gate lock sees to it, for the runner's jobs and the gate
  tool's runs alike). No check on main after a merge, if the branch's ran on that main.
