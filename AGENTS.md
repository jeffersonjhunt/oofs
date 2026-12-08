# Working here

The owner's rules for every One Off repository are in oo-2's AGENTS.md. This is how testing goes here.

## Testing: in proportion to the change

The owner's rule: the testing effort is what limits how fast work moves, so size it to what the change can break.

- **While building:** the one test binary or script the change touches (`build/rel/btree`, `tests/test_tools.py`, ...).
- **A branch, once, at its end:** `tools/check.sh`, which is quick. Add `tools/fuse-check.sh` only if `fuse/` changed, or
  what it calls in the library did.
- **A release, or a change to the on-disk format, the intent log or crash recovery:** `tools/check.sh --long` and
  `tools/fuse-check.sh`.
- **Content** (a doc line, a page's text, a plan): read your own diff, run the one check that reads it or none, push.
- **New tests** guard behaviour someone could plausibly break in real use. Nothing pins incidental figures (sizes,
  counts, timings).
- **No mutants, and no breaking the code on purpose to watch a test fail,** but where a test guards something that
  matters and it isn't plain from reading it that it can fail.
- **One heavy check on the host at a time.** No check on main after a merge, if the branch's ran on that main.
