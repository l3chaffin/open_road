# Makefile for the engine, the player and the editor: Windows (w64devkit or MSYS2), Linux and macOS
#   make            build the player and the editor (player.exe and editor.exe on Windows; player and editor elsewhere)
#   make run        run the player (plays the project's main scene; default project: game_files)
#   make run PROJECT=path/to/folder   (also for make edit) use another project folder
#   make edit       run the editor
#   make models     regenerate the sample models in game_files/models
#   make test       build and run the tests in tests/ (engine, docs examples)
#   make test SAN=undefined          the tests built with sanitizers (see below)
#   make clean
#
# Layout:
#   src/engine/   engine library (renderer, scene objects, math, play sessions, default game module)
#   src/engine/shaders/  the renderer's GLSL files, compiled in (tools/embed_shaders.c); projects can override them
#   src/player/   the player: runs a scene with the engine's play session
#   src/editor/   editor UI and tools - talks to the game only through GameModule (the engine's default unless a game links its own)
#   third_party/  Lua 5.5, Box3D and raygui sources (compiled into libengine.a)
#   tools/        small helper programs (make_models.c writes the sample .glb files, embed_shaders.c the shader strings)
#   tests/        test programs (make test); tests/docs/ holds the docs' code examples
#   build/        intermediate object files and libengine.a
#   game_files/   the sample project: project.ini, scenes, prefabs, scripts, models, sounds

# The system: Windows, Linux or macOS. Programs end in .exe on Windows only ($(EXE)).
ifeq ($(OS),Windows_NT)
    PLATFORM := windows
else ifeq ($(shell uname -s),Darwin)
    PLATFORM := macos
else
    PLATFORM := linux
endif

# raylib's src folder, built in place (make -C <it> PLATFORM=PLATFORM_DESKTOP): the engine uses its
# headers (raylib.h, rlgl.h, external/cgltf.h) and libraylib.a
ifeq ($(PLATFORM),windows)
    RAYLIB_PATH ?= C:/raylib/raylib/src
    EXE    := .exe
    OSLIBS := -lopengl32 -lgdi32 -lwinmm -ldbghelp
else ifeq ($(PLATFORM),macos)
    RAYLIB_PATH ?= $(HOME)/raylib/src
    EXE    :=
    OSLIBS := -framework OpenGL -framework Cocoa -framework IOKit -framework CoreVideo -framework CoreAudio
else
    RAYLIB_PATH ?= $(HOME)/raylib/src
    EXE    :=
    OSLIBS := -lGL -lm -lpthread -ldl -lrt -lX11
endif

# make run / make edit PROJECT=dir: the project folder to open (default: game_files next to the executables)
PROJECT_ARG := $(if $(PROJECT),--project "$(PROJECT)")

# gcc unless CC is given (clang on macOS, where gcc is clang anyway)
ifeq ($(origin CC),default)
    CC := $(if $(filter macos,$(PLATFORM)),clang,gcc)
endif
CFLAGS  := -Wall -Wextra -std=c99 -O2 -I$(RAYLIB_PATH) -Isrc/engine
LDFLAGS := -L$(RAYLIB_PATH)
LDLIBS  := -lraylib $(OSLIBS)
# glibc hides POSIX names (strdup, M_PI...) from -std=c99 unless asked for them
ifeq ($(PLATFORM),linux)
    CFLAGS += -D_DEFAULT_SOURCE
endif
# Lua uses the POSIX calls (mkstemp, popen) outside Windows
LUA_OS_FLAGS := $(if $(filter windows,$(PLATFORM)),,-DLUA_USE_POSIX)

# Sanitizer builds, for `make test` only, in their own build folder (the normal objects are kept):
#   make test SAN=undefined          undefined behaviour (signed overflow, bad shifts, null or misaligned
#                                    pointers, array indexes out of range) stops the test on the spot.
#                                    w64devkit's gcc has no sanitizer runtime, so a check traps: the crash
#                                    report (build/san-undefined/tests/logs/crash-*.txt) gives the stack,
#                                    and addr2line -f -e <test>.exe <linked address> the source line.
#   make test SAN=address CC=clang   AddressSanitizer (out-of-bounds reads and writes, use after free)
#                                    plus the undefined behaviour checks, with messages. Needs clang with
#                                    its sanitizer runtimes (MSYS2 CLANG64); the CI workflow uses it.
#                                    The memory and crash tests are left out: they replace malloc and
#                                    the crash handler, which AddressSanitizer owns.
BUILD := build
ifeq ($(SAN),undefined)
    SAN_FLAGS := -fsanitize=undefined -fsanitize-trap=all
else ifeq ($(SAN),address)
    SAN_FLAGS := -fsanitize=address,undefined -fno-sanitize-recover=all
else ifneq ($(SAN),)
    $(error SAN is undefined or address, not '$(SAN)')
endif
ifneq ($(SAN),)
    ifneq ($(filter-out test,$(or $(MAKECMDGOALS),all)),)
        $(error SAN builds are for `make test` only)
    endif
    BUILD     := build/san-$(SAN)
    SAN_FLAGS += -g -O1 -fno-omit-frame-pointer
    CFLAGS    += $(SAN_FLAGS)
    LDFLAGS   += $(SAN_FLAGS)
endif

LUA_DIR    := third_party/lua/src
LUA_SRC    := $(filter-out $(LUA_DIR)/lua.c $(LUA_DIR)/luac.c, $(wildcard $(LUA_DIR)/*.c))
LUA_OBJ    := $(patsubst $(LUA_DIR)/%.c, $(BUILD)/lua/%.o, $(LUA_SRC))

RAYGUI_DIR := third_party/raygui
RAYGUI_OBJ := $(BUILD)/raygui/raygui.o

BOX3D_DIR  := third_party/box3d
BOX3D_SRC  := $(wildcard $(BOX3D_DIR)/src/*.c)
BOX3D_OBJ  := $(patsubst $(BOX3D_DIR)/src/%.c, $(BUILD)/box3d/%.o, $(BOX3D_SRC))
# Box3D is C17, built as a release build (NDEBUG: no internal asserts). The warnings turned
# off are ones its own code triggers with gcc.
BOX3D_CFLAGS := -std=gnu17 -O2 -DNDEBUG -Wall -Wextra -Wno-unused-value -Wno-unknown-pragmas \
                -Wno-cast-function-type -Wno-maybe-uninitialized -Wno-format-truncation -I$(BOX3D_DIR)/include

ENGINE_SRC := $(wildcard src/engine/*.c)
PLAYER_SRC := $(wildcard src/player/*.c)
EDITOR_SRC := $(wildcard src/editor/*.c)

ENGINE_OBJ := $(patsubst src/%.c, $(BUILD)/%.o, $(ENGINE_SRC))
PLAYER_OBJ := $(patsubst src/%.c, $(BUILD)/%.o, $(PLAYER_SRC))
EDITOR_OBJ := $(patsubst src/%.c, $(BUILD)/%.o, $(EDITOR_SRC))

ENGINE_LIB := $(BUILD)/libengine.a

# The engine's GLSL files, compiled in as strings (tools/embed_shaders.c); a project can override them
SHADER_SRC := $(wildcard src/engine/shaders/*.vs src/engine/shaders/*.fs)
SHADER_OBJ := $(BUILD)/engine/shaders_embed.o

# Add -mwindows to hide the console windows: make RELEASE=1 (Windows only: other systems open none)
ifeq ($(RELEASE)$(PLATFORM),1windows)
    LDFLAGS += -mwindows
endif

PLAYER := player$(EXE)
EDITOR := editor$(EXE)

all: $(PLAYER) $(EDITOR)

# The engine library includes Lua, Box3D and raygui, so programs link only -lengine
$(ENGINE_LIB): $(ENGINE_OBJ) $(SHADER_OBJ) $(LUA_OBJ) $(BOX3D_OBJ) $(RAYGUI_OBJ)
	ar rcs $@ $^

$(PLAYER): $(PLAYER_OBJ) $(ENGINE_LIB)
	$(CC) $(PLAYER_OBJ) -o $@ $(LDFLAGS) -L$(BUILD) -lengine $(LDLIBS)

# The editor hosts the engine's default game module (default_module.c in libengine.a).
# To host a game instead, link the game's objects (one of them defining GameModule_Get)
# before -lengine: the linker then leaves the default out.
# The editor carries the player inside it (src/editor/player_embed.c), so the editor works on its
# own; on Windows it also uses the system's folder picker (ole32, uuid).
EDITOR_LIBS := $(if $(filter windows,$(PLATFORM)),-lole32 -luuid)
$(EDITOR): $(EDITOR_OBJ) $(ENGINE_LIB)
	$(CC) $(EDITOR_OBJ) -o $@ $(LDFLAGS) -L$(BUILD) -lengine $(LDLIBS) $(EDITOR_LIBS)

$(BUILD)/editor/player_embed.o: $(PLAYER)

# Each layer only sees the headers it is allowed to use
$(BUILD)/engine/%.o: src/engine/%.c $(wildcard src/engine/*.h) | $(BUILD)/engine
	$(CC) $(CFLAGS) -I$(LUA_DIR) -I$(BOX3D_DIR)/include -I$(RAYGUI_DIR) -c $< -o $@

$(BUILD)/engine/shaders_embed.c: $(SHADER_SRC) $(BUILD)/embed_shaders$(EXE) | $(BUILD)/engine
	./$(BUILD)/embed_shaders$(EXE) $@ $(SHADER_SRC)

$(BUILD)/engine/shaders_embed.o: $(BUILD)/engine/shaders_embed.c
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/embed_shaders$(EXE): tools/embed_shaders.c | $(BUILD)/engine
	$(CC) -std=c99 -O2 -Wall -Wextra $< -o $@

$(BUILD)/player/%.o: src/player/%.c src/engine/engine.h | $(BUILD)/player
	$(CC) $(CFLAGS) -c $< -o $@

# Lua 5.5 (third_party/lua), compiled with its own settings
$(BUILD)/lua/%.o: $(LUA_DIR)/%.c | $(BUILD)/lua
	$(CC) -std=gnu99 -O2 -Wall -Wextra $(LUA_OS_FLAGS) $(SAN_FLAGS) -c $< -o $@

$(BUILD)/editor/%.o: src/editor/%.c $(wildcard src/editor/*.h) src/engine/engine.h | $(BUILD)/editor
	$(CC) $(CFLAGS) -Isrc/editor -DPLAYER_FILE=$(PLAYER) -c $< -o $@

# Box3D (third_party/box3d), compiled with its own settings. In sanitizer builds its alignment check
# is off: its block allocator stores free-list pointers in 4-byte-aligned elements (block_allocator.c),
# which x86 does without trouble; every other check stays on.
$(BUILD)/box3d/%.o: $(BOX3D_DIR)/src/%.c | $(BUILD)/box3d
	$(CC) $(BOX3D_CFLAGS) $(SAN_FLAGS) $(if $(SAN),-fno-sanitize=alignment) -c $< -o $@

# raygui (third_party/raygui): the UI controls of menus and HUDs (src/engine/ui_draw.c)
$(BUILD)/raygui/raygui.o: $(RAYGUI_DIR)/raygui.c $(RAYGUI_DIR)/raygui.h | $(BUILD)/raygui
	$(CC) -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function $(SAN_FLAGS) -I$(RAYLIB_PATH) -c $< -o $@

$(BUILD)/engine $(BUILD)/player $(BUILD)/editor $(BUILD)/lua $(BUILD)/box3d $(BUILD)/raygui:
	mkdir -p $@

run: $(PLAYER)
	./$(PLAYER) $(PROJECT_ARG)

edit: $(EDITOR)
	./$(EDITOR) $(PROJECT_ARG)

# Regenerate the sample models in game_files/models (tools/make_models.c)
models: $(BUILD)/make_models$(EXE)
	./$(BUILD)/make_models$(EXE)

$(BUILD)/make_models$(EXE): tools/make_models.c | $(BUILD)/engine
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

# Tests (tests/): each is a small program that returns non-zero when a check fails.
# They run in $(BUILD)/tests/run, on a fresh copy of game_files/models, scripts and prefabs,
# so they never change the real game_files. Run some of them with: make test TESTS="prefab docs"
TESTS       ?= model anim particles cull render instance pbr material probes reflections comp scene prefab format script tasks debug play lamp proc collision drive world project audio audiobus physics joint ragdoll footik combat character nav sequence save ui pack crash memory docs
TEST_DIR    := $(BUILD)/tests
TEST_CFLAGS := $(CFLAGS) -I$(LUA_DIR) -Itests -Itests/docs
# The memory test wraps malloc with GNU ld's --wrap, which macOS's linker lacks
RUN_TESTS   := $(if $(filter address,$(SAN)),$(filter-out memory crash,$(TESTS)),$(TESTS))
ifeq ($(PLATFORM),macos)
    RUN_TESTS := $(filter-out memory,$(RUN_TESTS))
endif
TEST_EXE    := $(patsubst %,$(TEST_DIR)/%_test$(EXE),$(filter-out docs,$(RUN_TESTS)))
DOC_OBJ     := $(TEST_DIR)/doc_examples.o $(TEST_DIR)/doc_examples_game.o
ifneq ($(filter docs,$(RUN_TESTS)),)
    TEST_EXE += $(TEST_DIR)/lua_doc_test$(EXE) $(TEST_DIR)/doc_check$(EXE)
endif

test: $(TEST_EXE)
	sh tests/run_tests.sh $(TEST_DIR) "$(EXE)" $(RUN_TESTS)

# The test names, for scripts (CI picks from them)
list-tests:
	@echo $(TESTS)

$(TEST_DIR)/%_test$(EXE): tests/%_test.c tests/test.h $(ENGINE_LIB) | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) $< -o $@ $(LDFLAGS) -L$(BUILD) -lengine $(LDLIBS)

# The memory test counts every allocation: malloc and friends go through its own wrappers
$(TEST_DIR)/memory_test$(EXE): tests/memory_test.c tests/test.h $(ENGINE_LIB) | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) $< -o $@ $(LDFLAGS) -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free -L$(BUILD) -lengine $(LDLIBS)

# The docs' C examples: compiled against the current headers and linked into lua_doc_test
# (doc_examples.c has its own GameModule_Get, renamed so it does not clash with the engine's default)
$(TEST_DIR)/doc_examples.o: tests/docs/doc_examples.c src/engine/engine.h | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) -DGameModule_Get=DocModule_Get -c $< -o $@

$(TEST_DIR)/doc_examples_game.o: tests/docs/doc_examples_game.c src/engine/engine.h | $(TEST_DIR)
	$(CC) $(TEST_CFLAGS) -c $< -o $@

$(TEST_DIR)/lua_doc_test$(EXE): tests/docs/lua_doc_test.c tests/docs/html_blocks.h $(DOC_OBJ) $(ENGINE_LIB)
	$(CC) $(TEST_CFLAGS) $< $(DOC_OBJ) -o $@ $(LDFLAGS) -L$(BUILD) -lengine $(LDLIBS)

$(TEST_DIR)/doc_check$(EXE): tests/docs/doc_check.c tests/docs/html_blocks.h | $(TEST_DIR)
	$(CC) $(CFLAGS) -Itests/docs $< -o $@ $(LDFLAGS) $(LDLIBS)

$(TEST_DIR):
	mkdir -p $@

clean:
	rm -rf build $(PLAYER) $(EDITOR)

.PHONY: all run edit clean models test list-tests
