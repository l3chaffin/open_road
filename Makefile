# Makefile for the engine, the player and the editor (raylib + w64devkit on Windows)
#   make            build player.exe and editor.exe
#   make run        run the player (plays the project's main scene; default project: game_files)
#   make run PROJECT=path/to/folder   (also for make edit) use another project folder
#   make edit       run the editor
#   make models     regenerate the sample models in game_files/models
#   make test       build and run the tests in tests/ (engine, docs examples)
#   make clean
#
# Layout:
#   src/engine/   engine library (renderer, scene objects, math, play sessions, default game module)
#   src/engine/shaders/  the renderer's GLSL files, compiled in (tools/embed_shaders.c); projects can override them
#   src/player/   player.exe: runs a scene with the engine's play session
#   src/editor/   editor UI and tools - talks to the game only through GameModule (the engine's default unless a game links its own)
#   third_party/  Lua 5.5, Box3D and raygui sources (compiled into libengine.a)
#   tools/        small helper programs (make_models.c writes the sample .glb files, embed_shaders.c the shader strings)
#   tests/        test programs (make test); tests/docs/ holds the docs' code examples
#   build/        intermediate object files and libengine.a
#   game_files/   the sample project: project.ini, scenes, prefabs, scripts, models, sounds

RAYLIB_PATH ?= C:/raylib/raylib/src

# make run / make edit PROJECT=dir: the project folder to open (default: game_files next to the executables)
PROJECT_ARG := $(if $(PROJECT),--project "$(PROJECT)")

CC      := gcc
CFLAGS  := -Wall -Wextra -std=c99 -O2 -I$(RAYLIB_PATH) -Isrc/engine
LDFLAGS := -L$(RAYLIB_PATH)
LDLIBS  := -lraylib -lopengl32 -lgdi32 -lwinmm -ldbghelp

LUA_DIR    := third_party/lua/src
LUA_SRC    := $(filter-out $(LUA_DIR)/lua.c $(LUA_DIR)/luac.c, $(wildcard $(LUA_DIR)/*.c))
LUA_OBJ    := $(patsubst $(LUA_DIR)/%.c, build/lua/%.o, $(LUA_SRC))

RAYGUI_DIR := third_party/raygui
RAYGUI_OBJ := build/raygui/raygui.o

BOX3D_DIR  := third_party/box3d
BOX3D_SRC  := $(wildcard $(BOX3D_DIR)/src/*.c)
BOX3D_OBJ  := $(patsubst $(BOX3D_DIR)/src/%.c, build/box3d/%.o, $(BOX3D_SRC))
# Box3D is C17, built as a release build (NDEBUG: no internal asserts). The warnings turned
# off are ones its own code triggers with gcc.
BOX3D_CFLAGS := -std=gnu17 -O2 -DNDEBUG -Wall -Wextra -Wno-unused-value -Wno-unknown-pragmas \
                -Wno-cast-function-type -Wno-maybe-uninitialized -I$(BOX3D_DIR)/include

ENGINE_SRC := $(wildcard src/engine/*.c)
PLAYER_SRC := $(wildcard src/player/*.c)
EDITOR_SRC := $(wildcard src/editor/*.c)

ENGINE_OBJ := $(patsubst src/%.c, build/%.o, $(ENGINE_SRC))
PLAYER_OBJ := $(patsubst src/%.c, build/%.o, $(PLAYER_SRC))
EDITOR_OBJ := $(patsubst src/%.c, build/%.o, $(EDITOR_SRC))

ENGINE_LIB := build/libengine.a

# The engine's GLSL files, compiled in as strings (tools/embed_shaders.c); a project can override them
SHADER_SRC := $(wildcard src/engine/shaders/*.vs src/engine/shaders/*.fs)
SHADER_OBJ := build/engine/shaders_embed.o

# Add -mwindows to hide the console windows: make RELEASE=1
ifeq ($(RELEASE),1)
    LDFLAGS += -mwindows
endif

all: player.exe editor.exe

# The engine library includes Lua, Box3D and raygui, so programs link only -lengine
$(ENGINE_LIB): $(ENGINE_OBJ) $(SHADER_OBJ) $(LUA_OBJ) $(BOX3D_OBJ) $(RAYGUI_OBJ)
	ar rcs $@ $^

player.exe: $(PLAYER_OBJ) $(ENGINE_LIB)
	$(CC) $(PLAYER_OBJ) -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS)

# The editor hosts the engine's default game module (default_module.c in libengine.a).
# To host a game instead, link the game's objects (one of them defining GameModule_Get)
# before -lengine: the linker then leaves the default out.
# The editor carries the player inside it (src/editor/player_embed.c), so editor.exe works on its
# own; it also uses the system's folder picker (ole32, uuid).
editor.exe: $(EDITOR_OBJ) $(ENGINE_LIB)
	$(CC) $(EDITOR_OBJ) -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS) -lole32 -luuid

build/editor/player_embed.o: player.exe

# Each layer only sees the headers it is allowed to use
build/engine/%.o: src/engine/%.c $(wildcard src/engine/*.h) | build/engine
	$(CC) $(CFLAGS) -I$(LUA_DIR) -I$(BOX3D_DIR)/include -I$(RAYGUI_DIR) -c $< -o $@

build/engine/shaders_embed.c: $(SHADER_SRC) build/embed_shaders.exe | build/engine
	./build/embed_shaders.exe $@ $(SHADER_SRC)

build/engine/shaders_embed.o: build/engine/shaders_embed.c
	$(CC) $(CFLAGS) -c $< -o $@

build/embed_shaders.exe: tools/embed_shaders.c | build/engine
	$(CC) -std=c99 -O2 -Wall -Wextra $< -o $@

build/player/%.o: src/player/%.c src/engine/engine.h | build/player
	$(CC) $(CFLAGS) -c $< -o $@

# Lua 5.5 (third_party/lua), compiled with its own settings
build/lua/%.o: $(LUA_DIR)/%.c | build/lua
	$(CC) -std=gnu99 -O2 -Wall -Wextra -c $< -o $@

build/editor/%.o: src/editor/%.c $(wildcard src/editor/*.h) src/engine/engine.h | build/editor
	$(CC) $(CFLAGS) -Isrc/editor -c $< -o $@

# Box3D (third_party/box3d), compiled with its own settings
build/box3d/%.o: $(BOX3D_DIR)/src/%.c | build/box3d
	$(CC) $(BOX3D_CFLAGS) -c $< -o $@

# raygui (third_party/raygui): the UI controls of menus and HUDs (src/engine/ui_draw.c)
build/raygui/raygui.o: $(RAYGUI_DIR)/raygui.c $(RAYGUI_DIR)/raygui.h | build/raygui
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I$(RAYLIB_PATH) -c $< -o $@

build/engine build/player build/editor build/lua build/box3d build/raygui:
	mkdir -p $@

run: player.exe
	./player.exe $(PROJECT_ARG)

edit: editor.exe
	./editor.exe $(PROJECT_ARG)

# Regenerate the sample models in game_files/models (tools/make_models.c)
models: build/make_models.exe
	./build/make_models.exe

build/make_models.exe: tools/make_models.c | build/engine
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

# Tests (tests/): each is a small program that returns non-zero when a check fails.
# They run in build/tests/run, on a fresh copy of game_files/models, scripts and prefabs,
# so they never change the real game_files. Run some of them with: make test TESTS="prefab docs"
TESTS       ?= model anim particles cull render instance pbr material probes comp scene prefab format script tasks debug play lamp proc collision drive world project audio audiobus physics character nav sequence save ui pack crash memory docs
TEST_DIR    := build/tests
TEST_CFLAGS := $(CFLAGS) -I$(LUA_DIR) -Itests -Itests/docs
TEST_EXE    := $(patsubst %,$(TEST_DIR)/%_test.exe,$(filter-out docs,$(TESTS)))
DOC_OBJ     := $(TEST_DIR)/doc_examples.o $(TEST_DIR)/doc_examples_game.o
ifneq ($(filter docs,$(TESTS)),)
    TEST_EXE += $(TEST_DIR)/lua_doc_test.exe $(TEST_DIR)/doc_check.exe
endif

test: $(TEST_EXE)
	sh tests/run_tests.sh $(TESTS)

$(TEST_DIR)/%_test.exe: tests/%_test.c tests/test.h $(ENGINE_LIB) | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) $< -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS)

# The memory test counts every allocation: malloc and friends go through its own wrappers
$(TEST_DIR)/memory_test.exe: tests/memory_test.c tests/test.h $(ENGINE_LIB) | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) $< -o $@ $(LDFLAGS) -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free -Lbuild -lengine $(LDLIBS)

# The docs' C examples: compiled against the current headers and linked into lua_doc_test
# (doc_examples.c has its own GameModule_Get, renamed so it does not clash with the engine's default)
$(TEST_DIR)/doc_examples.o: tests/docs/doc_examples.c src/engine/engine.h | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) -DGameModule_Get=DocModule_Get -c $< -o $@

$(TEST_DIR)/doc_examples_game.o: tests/docs/doc_examples_game.c src/engine/engine.h | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) -c $< -o $@

$(TEST_DIR)/lua_doc_test.exe: tests/docs/lua_doc_test.c tests/docs/html_blocks.h $(DOC_OBJ) $(ENGINE_LIB)
	$(CC) $(TEST_CFLAGS) $< $(DOC_OBJ) -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS)

$(TEST_DIR)/doc_check.exe: tests/docs/doc_check.c tests/docs/html_blocks.h | $(TEST_DIR)
	$(CC) $(CFLAGS) -Itests/docs $< -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_DIR):
	mkdir -p $@

clean:
	rm -rf build player.exe editor.exe

.PHONY: all run edit clean models test
