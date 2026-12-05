// Project test: project.ini, the data folder (relative and absolute), input names, actions and
// the Lua input functions
#include "test.h"

static int errors = 0;
static char lastErr[512];
static void LogCb(int level, const char *t) { printf("  [%d] %s\n", level, t); if (level >= LOG_ERROR) { errors++; snprintf(lastErr, sizeof(lastErr), "%s", t); } }

int main(void)
{
    Test_Open("project_test");
    Script_SetLogFunc(LogCb);

    // ---- the sample project (Test_Open loaded the copy of game_files) ----
    const Project *pj = Project_Get();
    CHECK(pj->hasFile && strcmp(pj->name, "Open Road") == 0, "name from project.ini ('%s')", pj->name);
    CHECK(strcmp(pj->mainScene, "main.scene") == 0 && strcmp(pj->generator, "scripts/world.lua") == 0, "scene and generator");
    CHECK(pj->windowWidth == 1600 && pj->windowHeight == 900, "window size");
    CHECK(strcmp(Data_Dir(), DEFAULT_PROJECT_DIR) == 0, "data folder '%s'", Data_Dir());
    CHECK(strcmp(Data_Path("models/crate.glb"), "game_files/models/crate.glb") == 0, "Data_Path");
    int jump = Input_ActionIndex("jump");
    CHECK(jump >= 0 && Input_ActionIndex("throttle") >= 0 && Input_ActionIndex("nope") < 0, "actions from [input] (%d)", Input_ActionCount());
    CHECK(strcmp(Input_ActionBindings(jump), "key:space, pad:a") == 0, "bindings as text: '%s'", Input_ActionBindings(jump));
    CHECK(!Input_ActionDown(jump) && Input_ActionValue(jump) == 0 && !Input_ActionPressed(jump), "nothing pressed in a test");

    // ---- names and bindings ----
    CHECK(Input_KeyByName("a") == KEY_A && Input_KeyByName("7") == KEY_SEVEN && Input_KeyByName("f12") == KEY_F12, "key names");
    CHECK(Input_KeyByName("f13") == 0 && Input_KeyByName("f1x") == 0 && Input_KeyByName("nope") == 0, "unknown keys");
    CHECK(Input_KeyByName("shift") == KEY_LEFT_SHIFT && Input_KeyByName2("shift") == KEY_RIGHT_SHIFT && Input_KeyByName2("a") == 0, "both shift keys");
    CHECK(Input_MouseButtonByName("right") == MOUSE_BUTTON_RIGHT && Input_MouseButtonByName("x") == -1, "mouse names");
    CHECK(Input_PadButtonByName("a") == GAMEPAD_BUTTON_RIGHT_FACE_DOWN && Input_PadButtonByName("q") == 0, "pad button names");
    CHECK(Input_PadAxisByName("right_y") == GAMEPAD_AXIS_RIGHT_Y && Input_PadAxisByName("q") == -1, "pad axis names");
    CHECK(Input_Bind("fire", "mouse:left, pad:rt, key:f, pad:right_x-"), "bind several");
    CHECK(Input_Bind("fire", "key:f"), "binding twice is fine");
    int fire = Input_ActionIndex("fire");
    CHECK(strcmp(Input_ActionBindings(fire), "mouse:left, pad:rt, key:f, pad:right_x-") == 0, "'%s'", Input_ActionBindings(fire));
    CHECK(!Input_Bind("fire", "key:nope") && !Input_Bind("fire", "pad:a+") && !Input_Bind("fire", "joy:a") && !Input_Bind("", "key:a"), "bad bindings");
    CHECK(!Input_Bind("this_action_name_is_far_too_long_to_keep", "key:a"), "long action name");

    // ---- another project, by relative path, with its own data ----
    MakeDirectory("_proj2/models");
    MakeDirectory("_proj2/scripts");
    SaveFileText("_proj2/project.ini",
        "# a test project\n"
        "name = Second Game   # comment after a value\n"
        "main_scene = levels/one.scene\n"
        "window_width = 800\n"
        "bogus = 1\n"
        "[input]\n"
        "jump = key:j\n"
        "shoot = mouse:left, pad:x\n");
    int size = 0;
    unsigned char *glb = LoadFileData("game_files/models/crate.glb", &size);
    CHECK(glb && SaveFileData("_proj2/models/box.glb", glb, size), "copy a model");
    UnloadFileData(glb);
    CHECK(Project_Load("_proj2/"), "load _proj2");
    CHECK(strcmp(Data_Dir(), "_proj2") == 0, "trailing slash dropped: '%s'", Data_Dir());
    CHECK(strcmp(pj->name, "Second Game") == 0 && strcmp(pj->mainScene, "levels/one.scene") == 0, "values ('%s')", pj->name);
    CHECK(pj->windowWidth == 800 && pj->windowHeight == 900 && pj->generator[0] == 0, "defaults for missing keys");
    CHECK(Input_ActionCount() == 2 && Input_ActionIndex("throttle") < 0, "the old actions are gone (%d)", Input_ActionCount());
    CHECK(strcmp(Input_ActionBindings(Input_ActionIndex("jump")), "key:j") == 0, "this project's jump");
    Res_Clear();
    CHECK(Res_Model("models/box.glb")->ok, "a model of the project");
    CHECK(!Res_Model("models/crate.glb")->ok, "not the sample project's");
    char files[8][OBJ_NAME];
    CHECK(Res_ListFiles(Res_ModelExtensions, 3, files, 8) == 1 && strcmp(files[0], "models/box.glb") == 0, "file list of the project");

    // Scripts of the project, with the Lua input functions
    SaveFileText("_proj2/scripts/input_t.lua",
        "function on_update(self)\n"
        "  assert(input.action('jump') == false and input.action_value('shoot') == 0, 'actions up')\n"
        "  assert(input.axis('jump', 'shoot') == 0 and not input.action_pressed('jump') and not input.action_released('jump'))\n"
        "  input.bind('dash', 'key:q, pad:b')\n"
        "  assert(input.action('dash') == false)\n"
        "  assert(not pcall(input.action, 'missing'), 'unknown action raises')\n"
        "  assert(not pcall(input.bind, 'x', 'key:nope'), 'bad binding raises')\n"
        "  assert(not input.down('space') and not input.released('shift') and not input.pressed('f5'))\n"
        "  assert(not pcall(input.down, 'nokey'), 'unknown key raises')\n"
        "  assert(not input.mouse_down() and not input.mouse_pressed('right') and not input.mouse_released('middle'))\n"
        "  local x, y = input.mouse_position(); assert(type(x) == 'number' and type(y) == 'number')\n"
        "  local dx, dy = input.mouse_delta(); assert(dx == 0 and dy == 0 and input.wheel() == 0)\n"
        "  assert(not input.pad_connected(3) and not input.pad_down('a') and not input.pad_pressed('start', 1))\n"
        "  assert(input.pad_axis('left_x') == 0 and input.pad_axis('rt', 2) == 0)\n"
        "  assert(not pcall(input.pad_axis, 'nope') and not pcall(input.pad_down, 'nope') and not pcall(input.mouse_down, 'nope'))\n"
        "  self.node.name = 'done'\n"
        "end\n");
    Scene_Clear();
    int n = Scene_Create(CLS_NODE3D, Scene_Root());
    snprintf(((ScriptData *)Obj_AddComp(Scene_Get(n), COMP_SCRIPT))->path, OBJ_NAME, "scripts/input_t.lua");
    Script_Begin();
    Script_Update(1.0f/60, true);
    Script_End();
    CHECK(strcmp(Scene_Get(n)->name, "done") == 0 && errors == 0, "Lua input functions (%s)", lastErr);
    CHECK(Input_ActionIndex("dash") >= 0, "input.bind added an action");

    // ---- absolute path, relative paths of files ----
    char abs[DATA_PATH_MAX];
    snprintf(abs, sizeof(abs), "%s/_proj2", GetWorkingDirectory());
    CHECK(Project_Load(abs), "load by absolute path");
    char rel[OBJ_NAME + 64];
    CHECK(Data_RelativePath(TextFormat("%s/models/box.glb", abs), rel, sizeof(rel)) && strcmp(rel, "models/box.glb") == 0, "absolute file -> '%s'", rel);
    CHECK(Data_RelativePath("_proj2\\scripts\\input_t.lua", rel, sizeof(rel)) && strcmp(rel, "scripts/input_t.lua") == 0, "relative file -> '%s'", rel);
    CHECK(!Data_RelativePath("game_files/models/crate.glb", rel, sizeof(rel)), "a file outside the project");
    CHECK(!Data_RelativePath(abs, rel, sizeof(rel)), "the folder itself");
    CHECK(Res_Model("models/box.glb")->ok, "models load through an absolute folder");

    // ---- folders without project.ini, missing folders ----
    MakeDirectory("_proj3");
    CHECK(Project_Load("_proj3") && !pj->hasFile && strcmp(pj->name, "_proj3") == 0 && strcmp(pj->mainScene, "main.scene") == 0, "defaults ('%s')", pj->name);
    CHECK(Input_ActionCount() == 0, "no actions");
    CHECK(!Project_Load("_no_such_folder") && strcmp(Data_Dir(), "_no_such_folder") == 0, "missing folder");

    remove("_proj2/project.ini"); remove("_proj2/models/box.glb"); remove("_proj2/scripts/input_t.lua");
    Project_Load(DEFAULT_PROJECT_DIR);
    Res_Clear();
    return Test_Close("project_test");
}
