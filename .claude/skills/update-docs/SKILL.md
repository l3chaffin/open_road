---
name: update-docs
description: Update docs/ for engine changes since the last docs update
disable-model-invocation: true
context: fork
argument-hint: [optional note on what changed]
---

Update the HTML engine documentation in `docs/` for recent changes. Extra notes from me: $ARGUMENTS

1. Find what changed since the docs were last updated:
   - `git log -1 --format=%H -- docs/changelog.html` gives the last docs commit.
   - `git diff <that commit> --stat -- src game_files/scripts` lists changed files
     (includes uncommitted work). Then read only the diffs you need.
   - If no commit has touched `docs/` yet, use `git diff HEAD` plus my notes above.
2. List the public API (`src/engine/engine.h`), Lua functions, editor UI and behavior
   that changed. `grep` in `docs/` for those names to find the affected pages.
   Do not read pages that don't mention them; use `docs/index.html` to pick a page for new topics.
3. Fix what's now wrong on those pages (API, editor UI, screenshots in `docs/images/`).
   For anything new, add docs with tips and examples and link it from `docs/index.html`.
4. Add an entry at the top of `docs/changelog.html`.
5. Docs are about the engine; mention the game only in examples.
6. New or changed C examples also go in `tests/docs/doc_examples.c` (or
   `doc_examples_game.c` if they use the game). Run `make test TESTS=docs` and fix failures.
7. Reply with only: the pages you changed, and any screenshots I need to retake by hand.
