# Project: open-road
Small C99 game engine (raylib 6.2, Lua 5.5 scripting) with an editor, and a third-person driving game built on it.
- Build: `make`   Game: `./game`   Editor: `make edit`
- Tests: `make test`, or a subset: `make test TESTS="prefab collision"`. `docs` checks the docs' code examples.
- Layout:
  - `src/engine/`: engine library, no game code. Public API is `engine.h`.
  - `src/game/`: the game (car, player, world, classes)
  - `src/editor/`: the editor; it reaches the game only through `GameModule` (in `src/game/session.c`)
  - `third_party/lua/`: Lua 5.5 source, unmodified. Don't read or edit.
  - `game_files/`: scenes, prefabs, Lua scripts, models (`make models` regenerates models via `tools/`)
  - `docs/`: HTML engine docs. Don't read or edit unless asked; use `/update-docs`.
- Use `git diff` / `git log` to see what changed instead of rereading whole files.
- Scene files are large: inspect them with `grep`, never read them whole.
- After every change: build, fix all warnings, run the tests for the area you touched, then tell me what to test by playing.
- End each reply with: "Docs affected: <pages or none>".
