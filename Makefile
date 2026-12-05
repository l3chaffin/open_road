# Makefile for the engine, the game and the editor (raylib + w64devkit on Windows)
#   make            build game.exe and editor.exe
#   make run        run the game
#   make edit       run the editor
#   make models     regenerate the sample models in game_files/models
#   make test       build and run the tests in tests/ (engine, game, docs examples)
#   make clean
#
# Layout:
#   src/engine/   engine library (renderer, scene objects, math) - knows nothing about the game
#   src/game/     Open Road: world, classes, player, car, session (+ main.c for game.exe)
#   src/editor/   editor UI and tools - talks to the game only through GameModule
#   third_party/  Lua 5.5 source (compiled into libengine.a)
#   tools/        small helper programs (make_models.c writes the sample .glb files)
#   tests/        test programs (make test); tests/docs/ holds the docs' code examples
#   build/        intermediate object files and libengine.a
#   game_files/   scenes, models and screenshots used by the apps

RAYLIB_PATH ?= C:/raylib/raylib/src

CC      := gcc
CFLAGS  := -Wall -Wextra -std=c99 -O2 -I$(RAYLIB_PATH) -Isrc/engine
LDFLAGS := -L$(RAYLIB_PATH)
LDLIBS  := -lraylib -lopengl32 -lgdi32 -lwinmm

LUA_DIR    := third_party/lua/src
LUA_SRC    := $(filter-out $(LUA_DIR)/lua.c $(LUA_DIR)/luac.c, $(wildcard $(LUA_DIR)/*.c))
LUA_OBJ    := $(patsubst $(LUA_DIR)/%.c, build/lua/%.o, $(LUA_SRC))

ENGINE_SRC := $(wildcard src/engine/*.c)
GAME_SRC   := $(filter-out src/game/main.c, $(wildcard src/game/*.c))
EDITOR_SRC := $(wildcard src/editor/*.c)

ENGINE_OBJ := $(patsubst src/%.c, build/%.o, $(ENGINE_SRC))
GAME_OBJ   := $(patsubst src/%.c, build/%.o, $(GAME_SRC))
EDITOR_OBJ := $(patsubst src/%.c, build/%.o, $(EDITOR_SRC))
MAIN_OBJ   := build/game/main.o

ENGINE_LIB := build/libengine.a

# Add -mwindows to hide the console windows: make RELEASE=1
ifeq ($(RELEASE),1)
    LDFLAGS += -mwindows
endif

all: game.exe editor.exe

# The engine library includes Lua, so games and the editor link only -lengine
$(ENGINE_LIB): $(ENGINE_OBJ) $(LUA_OBJ)
	ar rcs $@ $^

game.exe: $(MAIN_OBJ) $(GAME_OBJ) $(ENGINE_LIB)
	$(CC) $(MAIN_OBJ) $(GAME_OBJ) -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS)

editor.exe: $(EDITOR_OBJ) $(GAME_OBJ) $(ENGINE_LIB)
	$(CC) $(EDITOR_OBJ) $(GAME_OBJ) -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS)

# Each layer only sees the headers it is allowed to use
build/engine/%.o: src/engine/%.c src/engine/engine.h | build/engine
	$(CC) $(CFLAGS) -I$(LUA_DIR) -c $< -o $@

# Games may include lua.h to add their own Lua functions (Script_AddFunction)
build/game/%.o: src/game/%.c src/game/game.h src/engine/engine.h | build/game
	$(CC) $(CFLAGS) -Isrc/game -I$(LUA_DIR) -c $< -o $@

# Lua 5.5 (third_party/lua), compiled with its own settings
build/lua/%.o: $(LUA_DIR)/%.c | build/lua
	$(CC) -std=gnu99 -O2 -Wall -Wextra -c $< -o $@

build/editor/%.o: src/editor/%.c src/editor/ui.h src/engine/engine.h | build/editor
	$(CC) $(CFLAGS) -Isrc/editor -c $< -o $@

build/engine build/game build/editor build/lua:
	mkdir -p $@

run: game.exe
	./game.exe

edit: editor.exe
	./editor.exe

# Regenerate the sample models in game_files/models (tools/make_models.c)
models: build/make_models.exe
	./build/make_models.exe

build/make_models.exe: tools/make_models.c | build/engine
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

# Tests (tests/): each is a small program that returns non-zero when a check fails.
# They run in build/tests/run, on a fresh copy of game_files/models and game_files/scripts,
# so they never change the real game_files. Run some of them with: make test TESTS="prefab docs"
TESTS       ?= model comp scene prefab script play lamp proc collision docs
TEST_DIR    := build/tests
TEST_CFLAGS := $(CFLAGS) -Isrc/game -I$(LUA_DIR) -Itests -Itests/docs
TEST_EXE    := $(patsubst %,$(TEST_DIR)/%_test.exe,$(filter-out docs,$(TESTS)))
DOC_OBJ     := $(TEST_DIR)/doc_examples.o $(TEST_DIR)/doc_examples_game.o
ifneq ($(filter docs,$(TESTS)),)
    TEST_EXE += $(TEST_DIR)/lua_doc_test.exe $(TEST_DIR)/doc_check.exe
endif

test: $(TEST_EXE)
	sh tests/run_tests.sh $(TESTS)

$(TEST_DIR)/%_test.exe: tests/%_test.c tests/test.h $(GAME_OBJ) $(ENGINE_LIB) | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) $< $(GAME_OBJ) -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS)

# The docs' C examples: compiled against the current headers and linked into lua_doc_test
# (doc_examples.c has its own GameModule_Get, renamed so it does not clash with the game's)
$(TEST_DIR)/doc_examples.o: tests/docs/doc_examples.c src/engine/engine.h | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) -DGameModule_Get=DocModule_Get -c $< -o $@

$(TEST_DIR)/doc_examples_game.o: tests/docs/doc_examples_game.c src/game/game.h src/engine/engine.h | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) -c $< -o $@

$(TEST_DIR)/lua_doc_test.exe: tests/docs/lua_doc_test.c tests/docs/html_blocks.h $(DOC_OBJ) $(GAME_OBJ) $(ENGINE_LIB)
	$(CC) $(TEST_CFLAGS) $< $(DOC_OBJ) $(GAME_OBJ) -o $@ $(LDFLAGS) -Lbuild -lengine $(LDLIBS)

$(TEST_DIR)/doc_check.exe: tests/docs/doc_check.c tests/docs/html_blocks.h | $(TEST_DIR)
	$(CC) $(CFLAGS) -Itests/docs $< -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_DIR):
	mkdir -p $@

clean:
	rm -rf build game.exe editor.exe

.PHONY: all run edit clean models test
