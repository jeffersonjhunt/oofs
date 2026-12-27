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
- **A branch, once, at its end, the gate:** `tools/check.sh`, which is quick: 34 seconds when measured on
  2026-12-25 (reported, not pinned; `--long` and `tools/fuse-check.sh` have not been measured). Add `tools/fuse-check.sh` only if `fuse/` changed, or
  what it calls in the library did.
- **The gate is `gate.sh --host any LOG tools/check.sh`,** from the branch's worktree (the fleet's gate tool,
  installed with the sdlc skills). A project's gate is what its instructions file says it is, and for this
  repository this line says it. It stays so until the owner says otherwise and this line is changed.
  - **A run on the fleet's Actions runner is a try, not the gate** (issue 13). `forge.py gate start oofs --ref
    BRANCH --sha "$(git rev-parse HEAD)"` dispatches `.gitea/workflows/gate.yaml` for a pushed commit: it runs
    `tools/check.sh` on a fresh clone, in this repository's builder image (`tools/builder/Dockerfile`), under
    the same lock on the build host, and for that command only puts the commit mark `gate` on the commit. That
    mark is to be compared with the gate, and does not stand for it. `--cmd` runs another command and leaves no
    mark.
  - **The runbook is `tools/builder/README.md`:** what must exist before the first dispatch, the checks that
    compare the two ways, who can do what with the workflow, what is still to prove on a host, and the undo.
    Nothing of this repository's has run on the runner yet (2026-12-27); the first dispatch is the
    coordinator's, on the owner's word.
  - `tests/test_gate.py` (part of `tools/check.sh`) holds the workflow and the Dockerfile. The workflow's
    `checkout`, `gate` and `commit status` steps are copies of the forge repository's workflow, held equal to
    its text at one commit: the test catches an edit here, and does not follow the forge. That text has run on
    a build host (the forge's runs 6 to 9, 2026-12-27: the checkout, the wait in the lock's queue, the command
    with exit 0 and 1, a cancel); **posting a mark has never yet run on a host.** A change to those steps is
    made in the forge first, then copied here with the test's hashes in one pull request.
  - A change to the Dockerfile, a comment too, makes a new image tag and one build on the next dispatch.
  - Nothing private goes in either file: this repository is mirrored publicly. The registry, the images and the
    logins come from the forge's variables and secrets.
- **A release, or a change to the on-disk format, the intent log or crash recovery:** `tools/check.sh --long` and
  `tools/fuse-check.sh`.
- **Content** (a doc line, a page's text, a plan): read your own diff, run the one check that reads it or none, push.
- **New tests** guard behaviour someone could plausibly break in real use. Nothing pins incidental figures (sizes,
  counts, timings).
- **No mutants, and no breaking the code on purpose to watch a test fail,** but where a test guards something that
  matters and it isn't plain from reading it that it can fail.
- **One heavy check on the host at a time.** No check on main after a merge, if the branch's ran on that main.
