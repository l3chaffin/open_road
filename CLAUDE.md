# Project: open-road
Small general-purpose C99 game engine (raylib 6.2, Lua 5.5 scripting) with an editor and a scene player.
- Build: `make`   Player: `make run`   Editor: `make edit` (another project folder: `make run PROJECT=dir`)
- Tests: `make test`, or a subset: `make test TESTS="prefab collision"`. `docs` checks the docs' code examples.
- Layout:
  - `src/engine/`: engine library, no game code. Public API is `engine.h`. GLSL lives in `src/engine/shaders/` (compiled in; a project's `shaders/` folder overrides a file). `play.c` is the generic play session; `default_module.c` is the default `GameModule`.
  - `src/editor/`: the editor; it reaches the game only through `GameModule` (`GameModule_Get`: the engine's default unless a game links its own)
  - `src/player/`: `player.exe`, runs a scene with the play session
  - `third_party/lua/`: Lua 5.5 source, do not read or edit if compiled version exists.
  - `third_party/box3d/`: Box3D 0.1.0 source, do not read or edit if compiled version exists.
  - `game_files/`: the sample project: `project.ini` (name, main scene, input actions), scenes, prefabs, Lua scripts, models (`make models` regenerates models via `tools/`). Engine data paths are relative to the project folder (`Data_Path`), never hard-coded.
  - `docs/`: HTML engine docs. Don't read or edit unless asked; use `/update-docs`.
- If raylib has a built in system (rendering, UI, file sytems, etc.), use that and integrate it with Lua scripting instead of making one from scratch.
- Use `git diff` / `git log` to see what changed instead of rereading whole files.
- Scene files are large: inspect them with `grep`, never read them whole.
- After every change: build, fix all warnings, run the tests for the area you touched, then tell me what to test by playing.
- End each reply with: "Docs affected: <pages or none>".
