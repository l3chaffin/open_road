// Engine public API: math helpers, mesh building, renderer, scene objects, play sessions and the game-module interface.
// Nothing in src/engine may include game or editor headers.
#ifndef ENGINE_H
#define ENGINE_H

#include "raylib.h"
#include "raymath.h"
#include "rlgl.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stddef.h>

// ----------------------------------------------------------------------------
// Projects (project.c)
//
// A project is a data folder: scenes, prefabs, scripts, models and sounds, plus an optional
// project.ini that names the game, its main scene, its window size and its input actions.
// Every data path in the engine (a Model's file, a script, a prefab) is relative to that folder.
// Programs pick it with --project <dir>; without it the folder is game_files next to the
// executables. project.ini is lines of key = value (# starts a comment):
//   name = My Game
//   main_scene = main.scene             (relative to the folder; default main.scene)
//   generator = scripts/world.lua       (builds the scene when main_scene is missing; optional)
//   window_width = 1600
//   window_height = 900
//   gravity = 0 -9.81 0                 (physics, m/s^2)
//   hud = ui/hud.ui                     (UI layout opened each time a scene starts playing; optional)
//   start_menu = ui/main_menu.ui        (UI layout opened once when play begins; optional)
//   pause_menu = ui/pause_menu.ui       (UI layout the "pause" input action opens and closes; optional)
//   [input]                             (named actions: see Input_Bind)
//   jump = key:space, pad:a
// ----------------------------------------------------------------------------
#define OBJ_NAME            260    // longest node name or data path (relative to the project folder), terminator included
#define DEFAULT_PROJECT_DIR "game_files"
#define PROJECT_FILE        "project.ini"
#define PROJECT_DIR_MAX     400
#define DATA_PATH_MAX       (PROJECT_DIR_MAX + OBJ_NAME + 16)  // room for the folder plus a data path

typedef struct Project {
    char dir[PROJECT_DIR_MAX];  // the data folder, '/' separators, no trailing '/'
    char name[64];              // default: the folder's name
    char mainScene[OBJ_NAME];    // relative to dir
    char generator[OBJ_NAME];    // "" = none
    int windowWidth, windowHeight;
    Vector3 gravity;            // m/s^2, default 0 -9.81 0
    char hud[OBJ_NAME], startMenu[OBJ_NAME], pauseMenu[OBJ_NAME];   // UI layouts (.ui), "" = none
    char layerNames[32][24];    // collision layer names ([layers]); "" = unnamed (layer 0: "default")
    unsigned layerMask[32];     // the layers each layer collides with (bit n = layer n); default: all
    bool hasFile;               // project.ini was found and read
} Project;

// Makes dir the data folder and reads its project.ini, if any (the input actions it defines
// replace the current ones). False if the folder does not exist; the data folder still changes.
bool Project_Load(const char *dir);
// For main(), before anything else: reads --project <dir> (relative to the current folder), changes
// the current folder to the executable's and loads the project (default: DEFAULT_PROJECT_DIR).
// False if the folder does not exist.
bool Project_LoadFromArgs(int argc, char **argv);
const Project *Project_Get(void);
// Collision layers, from the [layers] section of project.ini, one line per named layer:
//   <index> = <name> [: <layers it collides with>]      e.g.  3 = hitbox : enemy player
// Without a list a layer collides with every layer. Two layers collide only if each one's list
// has the other (physics bodies, the character controller and shape queries all follow this).
int Project_LayerIndex(const char *name);        // a layer by name or number ("3"); -1 if none
unsigned Project_LayerMask(int layer);           // the layers it collides with (all for a bad index)
const char *Data_Dir(void);                      // Project_Get()->dir
// Data_Dir()/rel. The result lives in one of 16 rotating buffers: copy it to keep it.
const char *Data_Path(const char *rel);
// The path of file (absolute, or relative to the current folder) relative to the data folder;
// false if it is not inside that folder
bool Data_RelativePath(const char *file, char *out, int size);

// ----------------------------------------------------------------------------
// File format versions (format.c)
//   Every text file the engine writes names its format version near the top:
//     scene / prefab   [scene format=2]          material   format = 1
//     sequence         open-road sequence 1      UI layout  format = 1 (in the layout section)
//     save             -- open-road save 1
//   A file without one is treated as version 1. Readers accept every version up to the one this
//   engine writes (older ones are upgraded as they are read) and refuse newer ones with a message,
//   so an older editor never opens a newer project's file and saves it back with data missing.
//   Baked binary files (navmesh, light and reflection probes, packs) keep a version in their magic and are rebaked.
// ----------------------------------------------------------------------------
typedef enum FileFormat { FORMAT_SCENE, FORMAT_MATERIAL, FORMAT_SEQUENCE, FORMAT_UI, FORMAT_SAVE, FORMAT_COUNT } FileFormat;
int Format_Version(FileFormat f);                // the version this engine writes
const char *Format_Name(FileFormat f);           // "scene", "material", ...
// version: what the file says (0 when it says nothing). True if this engine can read it; otherwise
// false with "<path> is a <name> file of format N, newer than this engine reads (M)..." in err.
// path may be NULL; err may be NULL.
bool Format_Readable(FileFormat f, int version, const char *path, char *err, int errSize);

// ----------------------------------------------------------------------------
// Log file and crash reports (log.c, crash.c)
//   Log_Start(name) sends every TraceLog line (raylib's, the engine's, Lua errors) to the console and
//   to logs/<name>.log in the executable's folder; the previous run's file is kept as
//   <name>.prev.log. The newest lines are also kept in memory for crash reports.
//   Crash_Install: a crash (access violation, stack overflow, abort or a failed assert, on any
//   thread) or a LOG_FATAL message writes logs/crash-<name>-<date>-<time>.txt (the reason, the
//   stack as module+offset, the last log lines) and, for a crash, a .dmp minidump for a debugger;
//   with showDialog a message box then names the report. Call both first thing in main.
// ----------------------------------------------------------------------------
void Log_Start(const char *name);                // name: "player", "editor"...
const char *Log_FilePath(void);                  // the log file, "" before Log_Start
int Log_Recent(char *out, int size);             // the newest lines (whole lines, oldest first); returns the length
void Crash_Install(bool showDialog);
const char *Crash_LastReport(void);              // the report this run wrote (a LOG_FATAL's), "" if none

// ----------------------------------------------------------------------------
// Data packs (pack.c): a project's data files in one file, for publishing a game
//   An exported game is the player executable with the project's files packed, either appended to the
//   executable or in PACK_FILE next to it. While a pack is mounted, everything raylib loads through
//   LoadFileData/LoadFileText (textures, models, sounds, fonts, shaders, scenes, scripts, project.ini)
//   comes from the pack when it holds the file, else from disk (saves, screenshots). Files are
//   DEFLATE-compressed when that makes them at least 5% smaller. A pack is at most 2 GB.
// ----------------------------------------------------------------------------
#define PACK_FILE "game.pak"

// The ending of an executable's name on this system: ".exe" on Windows, "" on Linux and macOS
#ifdef _WIN32
#define EXE_EXT ".exe"
#else
#define EXE_EXT ""
#endif

typedef struct PackStats {
    int files;
    unsigned long long bytes;       // the files' total size
    unsigned long long packed;      // the pack's size
    unsigned long long exeBytes;    // Pack_ExportGame: the player executable's size
} PackStats;

// Writes the files (paths relative to dataDir, '/' separators) as a pack: at the end of outFile when
// append (e.g. after an executable), else as the whole of outFile. On failure err says why.
bool Pack_Write(const char *outFile, bool append, const char *dataDir, const char *const *files, int count, PackStats *stats, char *err, int errSize);
// Mounts the pack at the end of file (a .pak, or an executable with a pack appended); false if it has none.
// Mounting replaces raylib's file loading callbacks; Pack_Unmount restores raylib's own.
bool Pack_Mount(const char *file);
// For a player's main(), before Project_LoadFromArgs: mounts the pack appended to the running executable,
// else PACK_FILE next to it. True if one is mounted: Project_LoadFromArgs then uses the executable's folder
// as the data folder (saves go there) unless --project names one.
bool Pack_MountGame(void);
void Pack_Unmount(void);
bool Pack_Mounted(void);
int Pack_FileCount(void);
const char *Pack_FileName(int i);           // relative to the data folder, sorted ignoring case; NULL past the end
bool Pack_Has(const char *file);            // file: a path in the data folder (as Data_Path gives); ignores case
bool Data_FileExists(const char *file);     // in the mounted pack or on disk: use it instead of FileExists for data files

// The data folder's files a game may read, relative to it and sorted: everything except screenshots/,
// saves/, export/, names starting with '.', editor_play.scene, *.old *.bak *.tmp *.sav *.pak, and the
// folder outDir when it is inside the data folder (may be NULL). Free the list with Pack_FreeList.
int Pack_ListDataFiles(const char *outDir, char ***out);
void Pack_FreeList(char **list, int count);

typedef struct PackExport {
    const char *playerExe;      // the player to copy (e.g. GameModule's exeName)
    const char *outDir;         // made if missing; must not be the data folder
    const char *exeName;        // the exported executable's name (EXE_EXT is added if missing)
    bool embed;                 // the pack goes inside the executable; else PACK_FILE next to it
    bool hideConsole;           // the executable opens no console window (Windows; other systems open none)
} PackExport;
// Exports the current project as a game: copies the player as outDir/exeName and packs the files of
// Pack_ListDataFiles. On failure err says why.
bool Pack_ExportGame(const PackExport *x, PackStats *stats, char *err, int errSize);

// ----------------------------------------------------------------------------
// Input (input.c): keys, mouse buttons and gamepads by name, and named actions
//
// Key names: "a".."z", "0".."9", "f1".."f12", "space", "enter", "tab", "backspace", "escape",
// "shift", "ctrl", "alt" (left or right), "up", "down", "left", "right", "insert", "delete",
// "home", "end", "page_up", "page_down", "minus", "equal", "comma", "period", "slash",
// "semicolon", "apostrophe", "grave", "backslash", "left_bracket", "right_bracket".
// Mouse buttons: "left", "right", "middle", "back", "forward".
// Gamepad buttons (Xbox layout): "a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start",
// "guide", "left_stick", "right_stick", "dpad_up", "dpad_down", "dpad_left", "dpad_right".
// Gamepad axes: "left_x", "left_y", "right_x", "right_y" (-1..1, +y is down), "lt", "rt" (0..1).
//
// An action is a name ("jump") bound to any number of inputs, written "key:space",
// "mouse:left", "pad:a", or "pad:left_x+" / "pad:left_y-" for one direction of an axis.
// An action is down while any of its inputs is; its value is 0..1 (an axis gives how far it
// is pushed). Gamepad bindings listen to every connected gamepad.
// ----------------------------------------------------------------------------
#define MAX_ACTIONS          48
#define MAX_ACTION_BINDINGS  6
#define ACTION_NAME          32
#define PAD_DEADZONE         0.2f    // stick values below this read as 0

int Input_KeyByName(const char *name);           // the KEY_* value, 0 if unknown
int Input_KeyByName2(const char *name);          // the second key a name stands for (right shift for "shift"), else 0
int Input_MouseButtonByName(const char *name);   // MOUSE_BUTTON_*, -1 if unknown
int Input_PadButtonByName(const char *name);     // GAMEPAD_BUTTON_*, 0 if unknown
int Input_PadAxisByName(const char *name);       // GAMEPAD_AXIS_*, -1 if unknown
float Input_PadAxis(int pad, int axis);          // with PAD_DEADZONE applied; triggers 0..1

// Adds an input to the action (creating it), e.g. Input_Bind("jump", "key:space"). Several
// bindings can be given at once, separated by commas. False if a binding is not understood.
bool Input_Bind(const char *action, const char *bindings);
void Input_ClearActions(void);
int Input_ActionCount(void);
const char *Input_ActionName(int i);
// The bindings of action i as text ("key:space, pad:a"), "" if i is out of range
const char *Input_ActionBindings(int i);
int Input_ActionIndex(const char *action);       // -1 if there is no such action
bool Input_ActionDown(int action);
bool Input_ActionPressed(int action);            // went down since the last Input_Update
bool Input_ActionReleased(int action);
float Input_ActionValue(int action);             // 0..1
// Call once a frame, after raylib polled the input (Script_Update does it for play sessions)
void Input_Update(void);

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------
static inline float Hash2(int x, int y)
{
    unsigned int h = (unsigned int)x*374761393u + (unsigned int)y*668265263u;
    h = (h ^ (h >> 13))*1274126177u;
    return (float)((h ^ (h >> 16)) & 0xffffff)/16777215.0f;
}
static inline float SmoothStep01(float e0, float e1, float x)
{
    float t = Clamp((x - e0)/(e1 - e0), 0.0f, 1.0f);
    return t*t*(3.0f - 2.0f*t);
}
static inline Color LerpColor(Color a, Color b, float t)
{
    t = Clamp(t, 0.0f, 1.0f);
    return (Color){ (unsigned char)(a.r + (b.r - a.r)*t), (unsigned char)(a.g + (b.g - a.g)*t),
                    (unsigned char)(a.b + (b.b - a.b)*t), (unsigned char)(a.a + (b.a - a.a)*t) };
}
static inline float RandF(float a, float b) { return a + (b - a)*((float)rand()/(float)RAND_MAX); }

// Mouse movement in physical pixels. With FLAG_WINDOW_HIGHDPI raylib reports scaled units,
// which would make camera look slower on high-DPI displays.
static inline Vector2 MouseLookDelta(void)
{
    Vector2 d = GetMouseDelta(), s = GetWindowScaleDPI();
    return (Vector2){ d.x*s.x, d.y*s.y };
}

static inline float AngleWrap(float a)
{
    while (a > PI) a -= 2*PI;
    while (a < -PI) a += 2*PI;
    return a;
}
static inline Matrix TRS(Vector3 t, Vector3 eulerXYZ, Vector3 s)
{
    Matrix m = MatrixMultiply(MatrixScale(s.x, s.y, s.z), MatrixRotateXYZ(eulerXYZ));
    return MatrixMultiply(m, MatrixTranslate(t.x, t.y, t.z));
}
// Rotation in YXZ order (degrees): applied Z, then X, then Y
static inline Matrix RotYXZ(Vector3 deg)
{
    return MatrixMultiply(MatrixMultiply(MatrixRotateZ(deg.z*DEG2RAD), MatrixRotateX(deg.x*DEG2RAD)), MatrixRotateY(deg.y*DEG2RAD));
}
// Inverse of RotYXZ for a pure rotation matrix
static inline Vector3 EulerYXZFromMatrix(Matrix m)
{
    Vector3 e;
    float sx = -m.m9;
    if (sx > 0.9999f || sx < -0.9999f)
    {
        e.x = (sx > 0 ? PI/2 : -PI/2);
        e.y = atan2f(-m.m2, m.m0);
        e.z = 0;
    }
    else
    {
        e.x = asinf(sx);
        e.y = atan2f(m.m8, m.m10);
        e.z = atan2f(m.m1, m.m5);
    }
    return (Vector3){ e.x*RAD2DEG, e.y*RAD2DEG, e.z*RAD2DEG };
}

// Deterministic per-object random numbers
typedef struct Rng { unsigned int s; } Rng;
static inline float RngF(Rng *r, float a, float b)
{
    r->s = r->s*1664525u + 1013904223u;
    return a + (b - a)*((float)(r->s >> 8)/16777216.0f);
}
static inline int RngI(Rng *r, int n) { int v = (int)RngF(r, 0, (float)n); return v >= n ? n - 1 : v; }

// ----------------------------------------------------------------------------
// Mesh builder (render.c)
// ----------------------------------------------------------------------------
// Unindexed triangles (3 vertices each), counter-clockwise seen from the front (OpenGL convention).
// Each triangle has a material id (Mat_Get): MB_SetMaterial sets it for the triangles added after it
// (0, the default material, until then). Vertices added without UVs get UV (0, 0) and no tangent.
typedef struct MeshBuilder {
    float *pos, *nrm, *uv;
    float *tan;                 // per vertex: tangent xyz and handedness w (+1 or -1); all 0 without UVs
    unsigned char *col;
    unsigned short *mat;        // per triangle: material id (kept on the CPU, not uploaded)
    int count, cap;             // vertices
    int curMat;                 // material of the next triangles (MB_SetMaterial)
} MeshBuilder;

void MB_Init(MeshBuilder *b);
void MB_Free(MeshBuilder *b);
void MB_SetMaterial(MeshBuilder *b, int mat);
void MB_Vertex(MeshBuilder *b, Vector3 p, Vector3 n, Color c);
void MB_VertexEx(MeshBuilder *b, Vector3 p, Vector3 n, Vector2 uv, Vector4 tan, Color c);
int MB_TriMaterial(const MeshBuilder *b, int tri);  // the material of triangle tri (vertices tri*3 .. tri*3 + 2)
void MB_DropTangents(MeshBuilder *b);   // frees a built mesh's tangents when no normal map needs them; it stays without, and appending it elsewhere gives raylib's default tangent
void MB_Tri(MeshBuilder *b, Vector3 a, Vector3 bb, Vector3 c, Vector3 na, Vector3 nb, Vector3 nc, Color ca, Color cb, Color cc);
void MB_Append(MeshBuilder *b, Mesh src, Matrix xf, Color c);              // its UVs and tangents too; triangles get b's current material
void MB_AppendBuilder(MeshBuilder *b, const MeshBuilder *src, Matrix xf);  // keeps each triangle's material
Mesh MB_Build(MeshBuilder *b);      // uploads (materials are dropped: one Mesh draws with one material); builder becomes empty

// ----------------------------------------------------------------------------
// Materials (material.c): glTF metallic-roughness materials, shared by id
//
// Every triangle of a MeshBuilder names a material. Material 0 is the default: no textures, white,
// so the vertex colors alone give the color (Shapes, build scripts, terrain, roads). Imported models
// define one material per material of their file, named "<file>#<index>". Material files (.mat,
// below) define one each, named by their path. The registry owns the textures.
// ----------------------------------------------------------------------------
#define MAX_MATERIALS 1024
enum { MAT_OPAQUE, MAT_MASK, MAT_BLEND };
typedef struct MaterialRes {
    char name[OBJ_NAME];        // "default", "models/robot.glb#2"
    Color baseColor;            // factor (sRGB), times the base texture and the vertex color
    float metallic, roughness;  // factors 0..1
    Vector3 emissive;           // factor (linear)
    float normalScale, occlusionStrength, alphaCutoff;
    int alphaMode;              // MAT_OPAQUE, MAT_MASK, MAT_BLEND
    bool doubleSided;           // both sides drawn (back faces are not culled)
    Vector2 uvScale;            // texture repeats: UVs are multiplied by it (0: 1)
    Texture2D baseTex, metallicTex, roughnessTex, normalTex, occlusionTex, emissiveTex;   // id 0: none
} MaterialRes;

MaterialRes Mat_DefaultValues(void);             // white, metallic 0, roughness 0.6, opaque, no textures, UV scale 1
// Defines the material called name (replacing one of that name, which keeps its id) and returns its id;
// the registry takes ownership of m's textures. 0 if the registry is full.
int Mat_Define(const char *name, const MaterialRes *m);
int Mat_Find(const char *name);                  // -1 if none
const MaterialRes *Mat_Get(int id);              // never NULL: the default material for an unknown id
int Mat_Count(void);
void Mat_Shutdown(void);                         // frees every material's textures (Render_Shutdown)

// Material files (.mat): a material saved as text, "key = value" lines (# starts a comment), keys as in
// Mat_FileProps. Texture paths are relative to the data folder; a missing map is left out. Shapes and
// Models name one in their Material property. The material is registered under the file's path the
// first time it is used, and reloaded when the file or one of its textures changes on disk.
//   base_color = 255 255 255 255      base_map = "textures/brick.png"
//   metallic = 0   roughness = 1      metallic_map, roughness_map (grayscale, red channel)
//   orm_map: one packed texture: occlusion in red, roughness in green, metallic in blue
//   normal_map, normal_scale          occlusion_map, occlusion_strength
//   emissive_color, emissive_strength, emissive_map
//   tiling = 1 (texture repeats; Shapes repeat once a meter)    pixelated (nearest filtering)
//   alpha_mode = 0 (0 opaque, 1 mask, 2 blend), alpha_cutoff, double_sided
typedef struct MaterialFile {
    Color baseColor;
    char baseMap[OBJ_NAME];
    float metallic, roughness;
    char metallicMap[OBJ_NAME], roughnessMap[OBJ_NAME], ormMap[OBJ_NAME];
    char normalMap[OBJ_NAME];
    float normalScale;
    char occlusionMap[OBJ_NAME];
    float occlusionStrength;
    Color emissiveColor;
    float emissiveStrength;     // 0: no glow
    char emissiveMap[OBJ_NAME];
    float tiling;
    bool pixelated;
    int alphaMode;              // MAT_OPAQUE, MAT_MASK, MAT_BLEND
    float alphaCutoff;
    bool doubleSided;
} MaterialFile;
extern const char *const Mat_Extensions[1];          // ".mat"
extern const char *const Mat_TextureExtensions[5];   // ".png", ".jpg", ".jpeg", ".tga", ".bmp"
void Mat_FileDefaults(MaterialFile *f);          // white, metallic 0, roughness 0.6, no maps
bool Mat_ReadFile(const char *rel, MaterialFile *f);         // false (and defaults) if missing, or of a newer format
bool Mat_WriteFile(const char *rel, const MaterialFile *f);  // makes the folder; false if it cannot write
// The material of a .mat file (rel relative to the data folder), loaded on first use; 0 (the default
// material) for "". A missing file gives a default material that fills in when the file appears.
int Mat_Load(const char *rel);
// Defines (or updates) the material of file rel from f without reading the file, e.g. while an editor
// changes it; the file's next change on disk is still picked up. Returns its id.
int Mat_ApplyFile(const char *rel, const MaterialFile *f);
// Goes up when a reload or apply changes what geometry built with the material depends on (normal
// map or not, alpha mode, double-sided); the other values are read when drawing. 0 for ""
int Mat_FileVersion(const char *rel);
// Why a map of the file's material is missing ("Could not load textures/x.jpg: ..."), NULL if every map loaded
const char *Mat_FileProblem(const char *rel);
int Mat_PollChanges(void);                       // reloads changed .mat files and their textures (Res_PollChanges calls it); returns how many

typedef struct Prims {
    Mesh cube, sphere, sphereLo, cyl, cylHi, cone, cone4, torus, sphereTiny, cylTiny;
} Prims;
extern Prims prim;

Mesh GenCapsule(float radius, float length, int slices, int rings);
Mesh GenBoxMesh(void);
Mesh GenSphereMesh(int rings, int slices);
Mesh GenCylMesh(int slices, bool caps);
Mesh GenConeMesh(int slices);
Mesh GenTorusMesh(float major, float minor, int seg, int sides);

// ----------------------------------------------------------------------------
// Renderer (render.c)
// ----------------------------------------------------------------------------
#define MAX_LIGHTS 12
typedef struct PointLight {
    Vector3 pos;
    Vector3 color;      // already scaled by intensity
    Vector3 dir;        // spot direction (normalized)
    float cosCone;      // < -1.5 means omni light
    float range;
} PointLight;

typedef struct Env {
    Vector3 sunDir;         // direction light travels (from sun to ground)
    Vector3 toSun;          // true sun direction (for the sun disc)
    Vector3 sunColor;
    Vector3 ambSky, ambGround;
    Vector3 skyTop, skyHorizon;
    Vector3 fogColor;
    float fogDensity;
    float night;            // 0 = day, 1 = full night
    float time;
    PointLight lights[MAX_LIGHTS];
    int lightCount;
    // Physical units (EnvironmentData.physicalUnits): light colors are luminance times preExposure,
    // lights fall off with the square of distance (Scene_AddLights takes candela)
    bool physical;
    float ev100;            // the exposure chosen for the scene's light level
    float preExposure;      // 1/(1.2 * 2^ev100): what luminance (cd/m2) is multiplied by
} Env;

void Render_Init(void);
void Render_Shutdown(void);
void Render_SetViewport(Rectangle r);     // 3D main pass renders into this screen rectangle (target pixels inside Render_BeginTarget)
void Render_ClearViewport(void);
// Render a frame into a texture instead of the screen: use these instead of raylib's Begin/EndTextureMode
// around the passes, so the shadow pass (which binds its own framebuffer) returns to rt, not the screen.
void Render_BeginTarget(RenderTexture2D rt);
void Render_EndTarget(void);
bool Render_TargetActive(void);
// HDR view: the passes between these draw into a float target the size of view (multisampled where
// the window would be), and Render_ViewEnd draws it into view through one post pass (exposure, the
// ACES curve, sRGB). Returns the view in the target's 2D units, for drawing a backdrop before the main
// pass. raylib's default drawing inside it takes its colors as final screen colors.
Rectangle Render_ViewBegin(Rectangle view);
void Render_ViewEnd(void);
bool Render_ViewActive(void);
void Render_SetExposure(float e);         // multiplies the HDR view before the tone curve (default 1)
float Render_Exposure(void);
// Post effects of the HDR view, applied by Render_ViewEnd (all off by default; Play_RenderView sets
// them from the scene's Environment). Bloom: the exposed image above a threshold, blurred over a
// chain of half-size levels and added back. SSAO: ambient occlusion from the view's depth (normal-
// oriented hemisphere samples, normals rebuilt from depth), darkening creases and contact spots.
typedef struct PostFx {
    bool bloom;
    float bloomIntensity;   // how much of the blurred light is added (0..)
    float bloomThreshold;   // exposed brightness where bloom starts (soft knee below it)
    float bloomSpread;      // 0..1: how much the wider levels count (larger, softer glow)
    bool ssao;
    float ssaoRadius;       // world units around a point searched for occluders
    float ssaoIntensity;    // power on the occlusion: 0 none, 1 as measured, more darker
    int ssaoSamples;        // samples per pixel (4..64)
    float ssaoDistance;     // fades out toward this view distance (fog and far terrain)
} PostFx;
void Render_SetPostFx(const PostFx *fx);  // NULL: all off
PostFx Render_PostFx(void);
// The engine's shaders (lit, depth, post, unlit, brdf, skyspec) are compiled in; a project overrides one
// with a file of the same name in its shaders/ folder (lit.vs, lit.fs, ...). Reloads overrides that
// changed (Res_PollChanges calls it); a file that does not compile keeps the shader as it was.
int Render_PollShaders(void);
unsigned int Window_MsaaFlag(void);      // before InitWindow: FLAG_MSAA_4X_HINT, or 0 on a display scaled 175% or more
void Window_FitToMonitor(void);          // shrink a high-DPI window that would not fit the monitor
// Saves what is on screen (the whole framebuffer, at its real size) as an image file. raylib's
// TakeScreenshot scales a high-DPI window's size twice and saves the picture in one corner.
bool Window_Screenshot(const char *path);
// The sun's shadow pass. Cascaded (what Play_RenderView does): Render_ShadowCascades fits
// SHADOW_CASCADES maps to slices of cam's view (aspect: the view's width over height), nearest
// sharpest, and returns their count; draw the shadow casters once per map, between
// Render_ShadowBeginCascade(i) and Render_ShadowEnd, starting at 0. Single map: Render_ShadowBegin
// covers a fixed square around center instead; end it with Render_ShadowEnd. The next main pass
// uses the maps made last.
#define SHADOW_CASCADES 4
int Render_ShadowCascades(Camera3D cam, float aspect, Vector3 sunDir);
void Render_ShadowBeginCascade(int i);
void Render_ShadowBegin(Vector3 center, Vector3 sunDir);
// Culling: whether a world-space box can show in the pass being drawn: inside the main pass's view
// frustum, or able to cast a shadow into the shadow map being drawn (true outside the passes).
// Render_ShadowTexel: the world units per texel of the shadow map being drawn (0 outside it), for
// skipping casters too small to show in it.
bool Render_BoxVisible(BoundingBox worldBox);
float Render_ShadowTexel(void);
long Render_TakeDrawCount(void);         // meshes drawn with the lit or depth shader since the last call
void Render_ShadowEnd(void);
bool Render_InShadowPass(void);
void Render_MainBegin(Camera3D cam, const Env *env);
void Render_MainEnd(void);
void SetMat(float spec, float shine, float refl, Vector3 emissive);
void SetMatDefault(void);
void SetWater(bool on);
void SetFogScale(float s);
// OpenGL conventions: counter-clockwise triangles face the viewer, and the 3D passes (between
// Render_ShadowBegin / End and Render_MainBegin / End) cull back faces. DrawPart culls the other
// side for a mirroring transform (negative scale), so mirrored nodes still show their outside.
// Double-sided drawing (water, thin cards) shows both sides until turned off or the pass ends.
void Render_SetDoubleSided(bool on);
void DrawPart(Mesh m, Matrix xf, Color c);
// DrawPart with material matId (Mat_Get): its base color times tint, its base texture by UV, its doubleSided
void DrawPartMat(Mesh m, Matrix xf, Color tint, int matId);
// DrawPartMat for count copies of m at once (GPU instancing), one world matrix each; mirror: they all
// mirror (negative scale). A project shader without instancing support (the instanceTransform attribute
// and the instanced uniform of lit.vs / depth.vs) draws them one by one instead.
void DrawPartMatInstanced(Mesh m, const Matrix *xf, int count, bool mirror, int matId);
bool Render_CanInstance(void);                   // the current pass's shader draws instances

// ----------------------------------------------------------------------------
// Scene objects (scene.c)
//
// Every object (node) has the engine fields below and a list of components.
// A component is a block of game data of any size with its own properties and hooks
// (geometry, ground snapping, shadows). The game registers component types with
// Comp_Register and classes with Scene_RegisterClass. A class is a template: it names
// the components each new object of that class starts with. The engine defines the
// basic node classes Node, Node3D, Model, Shape and Light (with their components); game
// objects are built from these as prefabs, with game components added where needed.
// ----------------------------------------------------------------------------
#define MAX_OBJECTS          65536  // id slots; arrays sized by this are static and only the pages in use are touched
#define MAX_CLASSES          64
#define MAX_COMPONENT_TYPES  64
#define MAX_COMPONENTS       12     // per object

enum { CLS_NODE, CLS_NODE3D, CLS_MODEL, CLS_SHAPE, CLS_LIGHT, CLS_PROC_MESH, CLS_TERRAIN, CLS_PATH, CLS_ENVIRONMENT, CLS_WATER, CLS_PARTICLES, CLS_PROBE_VOLUME, CLS_CAMERA, CLS_NAV_VOLUME, CLS_REFLECTION_PROBE, CLS_ENGINE_COUNT };   // game classes are numbered from CLS_ENGINE_COUNT
enum { COMP_MODEL, COMP_SCRIPT, COMP_SHAPE, COMP_LIGHT, COMP_PROC_MESH, COMP_COLLIDER, COMP_PROP, COMP_TERRAIN, COMP_PATH, COMP_ENVIRONMENT, COMP_WATER, COMP_AUDIO, COMP_RIGIDBODY, COMP_ANIMATOR, COMP_BONE_ATTACH, COMP_UI_CANVAS, COMP_PARTICLES, COMP_PROBE_VOLUME, COMP_CHARACTER, COMP_CAMERA_RIG, COMP_NAV_VOLUME, COMP_REFLECTION_PROBE, COMP_JOINT, COMP_RAGDOLL, COMP_RAGDOLL_BONE, COMP_FOOT_IK, COMP_ENGINE_COUNT };       // game components are numbered from COMP_ENGINE_COUNT

typedef struct Component {
    int type;                   // component type id from Comp_Register
    void *data;                 // ComponentInfo.size bytes, owned by the object
} Component;

// An Object owns its component data. Copying the struct with = or memcpy shares that
// data; use Obj_CopyInto for an independent copy and Obj_Release to free one.
typedef struct Object {
    int id, cls, parent;        // slot index, class id, parent id (-1 = root)
    float order;                // sort key among siblings (scene-tree order)
    bool alive;                 // false = deleted slot
    char name[OBJ_NAME];
    // Node3D
    bool visible;
    Vector3 pos, rot, scale;    // local transform; rot is in degrees
    // Prefabs (prefab.c)
    char prefab[OBJ_NAME];      // instance root: the .prefab file it was made from; "" otherwise
    bool prefabPart;            // made by the instance above it (comes from the prefab file, not saved as a node)
    int prefabSrc;              // instance root and parts: index of the matching node in the prefab
    // Components, in the order they were added
    int compCount;
    Component comps[MAX_COMPONENTS];
} Object;

// PT_FILE is a char[OBJ_NAME] path relative to the data folder; its enumNames list the accepted
// extensions (e.g. ".glb"), and the editor offers the matching files in the data folder
typedef enum { PT_FLOAT, PT_INT, PT_BOOL, PT_VEC3, PT_COLOR, PT_ENUM, PT_STRING, PT_FILE } PropType;

typedef struct PropDesc {
    const char *key;            // serialization key
    const char *label;          // inspector label
    PropType type;
    int offset;                 // byte offset into the component data (class props: into Object)
    float min, max, step;
    const char *const *enumNames;   // PT_ENUM: choices; PT_FILE: accepted extensions
    int enumCount;
    int flags;                  // PROP_RUNTIME...
} PropDesc;

// A runtime property is state that changes while the game plays (a speed, a steering angle).
// Scripts read and write it like any property, but it is not saved and the Inspector hides it.
#define PROP_RUNTIME 1
// A per-data property (ComponentInfo.dataProps), such as a build script's parameter. Its key and
// offset can differ between two copies of the same component, so compare them by key.
#define PROP_PARAM   2
#define MAX_PROPS    48     // most properties one component can have (fixed and per-data together)

// Property for field f of component data struct T. PT_STRING fields are char[OBJ_NAME].
#define PROP_OFFSET(T, f) (int)offsetof(T, f)

// The properties of a material file (MaterialFile, see Materials above), its keys in the file
extern const PropDesc Mat_FileProps[];
extern const int Mat_FilePropCount;

// Glowing part of an object's geometry (drawn separately with an emissive material)
#define MAX_GLOW 6
typedef struct GlowPart {
    Matrix local;
    Color color;
    Vector3 emissive;           // emissive at full glow; scaled by the glow level passed to Scene_Draw
    float spec, shine, refl;
    Mesh mesh;                  // shared mesh (prim.cube for Geo_AddGlow); not owned
} GlowPart;

typedef struct ObjGeometry {
    MeshBuilder mesh;           // local space, batched with other static objects
    GlowPart *glow;             // room for MAX_GLOW, allocated with the first one (most objects have none)
    int glowCount;
} ObjGeometry;

void Geo_AddGlow(ObjGeometry *g, Matrix local, Color color, Vector3 emissive, float spec, float shine, float refl);   // a cube
void Geo_AddGlowMesh(ObjGeometry *g, Mesh mesh, Matrix local, Color color, Vector3 emissive, float spec, float shine, float refl);

// A component type. All hooks are optional (NULL).
typedef struct ComponentInfo {
    const char *name;           // unique; used in scene files and the editor
    const char *desc;
    int size;                   // sizeof the data struct
    const PropDesc *props;      // offsets into the data struct (PROP_OFFSET)
    int propCount;
    bool addable;               // can be added to any node from the editor's Add Component menu
    void (*defaults)(void *data);                       // data starts zeroed
    // Static geometry in the object's local space. Every component of an object adds to the same geometry.
    void (*build)(const Object *o, const void *data, ObjGeometry *g);
    bool (*snapsToGround)(const void *data);            // the object snaps if any component says so
    bool (*castsShadow)(const void *data);              // the object casts no shadow if any component says no
    void (*describe)(const Object *o, const void *data, char *buf, int size);   // read-only inspector lines
    // For geometry that also depends on something outside the data, such as a file: return a number
    // that changes when that thing changes, and the geometry is rebuilt.
    int (*buildVersion)(const void *data);
    // Drawn every frame by Scene_Draw (also in the shadow pass), for things that move or animate
    // and so cannot be batched. world is the node's world transform.
    void (*draw)(const Object *o, const void *data, Matrix world);
    // Select the node with this fixed local box (for nodes drawn by a draw hook, which have no geometry to pick)
    bool usePickBox;
    BoundingBox pickBox;
    const char *icon;           // editor icon for a node of a plain class (Node, Node3D) with this component; NULL: none
    // Properties that depend on the data itself, listed after props (the ProceduralMesh component's
    // script parameters). Fills out with up to max descriptors with the PROP_PARAM flag and returns
    // how many. It may bring data up to date first (e.g. add a parameter the script now declares).
    int (*dataProps)(void *data, PropDesc *out, int max);
    // The object's built geometry is not batched or drawn by the scene (it still gives the node its
    // bounds and picking): the component's draw hook draws it instead, e.g. a skinned, animated model.
    bool (*drawsGeometry)(const Object *o, const void *data);
    // An extra transform between the node and its parent (applied after the node's own transform),
    // e.g. the bone of the parent's animated model the node is attached to. False: none.
    bool (*attach)(const Object *o, const void *data, Matrix *offset);
    // The values a PT_STRING property accepts for this object, offered by the editor as a list
    // (an animation's clip names, a skeleton's bones). Fills out with up to max and returns how many.
    int (*choices)(const Object *o, const void *data, const char *key, char out[][OBJ_NAME], int max);
} ComponentInfo;

int Comp_Register(const ComponentInfo *ci);      // returns the type id (0, 1, 2...); ci must stay valid
const ComponentInfo *Comp_Info(int type);        // NULL if unknown
int Comp_TypeCount(void);
int Comp_ByName(const char *name);               // -1 if unknown
// Every property of a component: its props, then its dataProps for this data. Returns how many (at most max).
int Comp_Props(int type, void *data, PropDesc *out, int max);

void *Obj_Comp(const Object *o, int type);       // the object's data for this type, or NULL
void *Obj_AddComp(Object *o, int type);          // adds with defaults (returns the existing data if present); NULL if full
bool Obj_RemoveComp(Object *o, int type);        // false if missing or required by the object's class
bool Obj_CompRequired(const Object *o, int type);    // the object's class (or a base class) lists this type
void Obj_CopyInto(Object *dst, const Object *src);   // deep copy; dst's own component data is freed first
void Obj_Release(Object *o);                     // frees the component data (the object keeps its other fields)
void Obj_Init(Object *o, int cls);               // an off-scene object of class cls with its defaults (free with Obj_Release)
bool Obj_Equal(const Object *a, const Object *b);    // engine fields and component data are identical
// Address of the property named key (class props first, then components), or NULL; *out gets its PropDesc.
// For a per-data property (PROP_PARAM), *out stays valid only until the next call.
void *Obj_FindProp(const Object *o, const char *key, const PropDesc **out);

// Typed access to a component: OBJ_COMP(o, COMP_TREE, TreeData)->height
#define OBJ_COMP(o, type, T) ((T *)Obj_Comp((o), (type)))

typedef struct ClassInfo {
    const char *name;
    const char *label;          // short name for create buttons (NULL: use name)
    const char *icon;           // editor icon name (NULL: inherit from the parent class)
    int parent;                 // parent class id, -1 for the root class
    const PropDesc *props;      // fields of Object itself (engine classes); game data belongs in components
    int propCount;
    const int *components;      // component types every new object gets (base classes' first); not removable
    int componentCount;
    bool creatable;             // can be added from the editor
    bool singleton;             // only one per scene, cannot be deleted
    bool hasTransform;
    const char *desc;
    bool usePickBox;            // select with a fixed box (objects the game draws itself); see also ComponentInfo.pickBox
    BoundingBox pickBox;
    // Optional. Runs for every class in the chain, base class first, after the components were added
    // with their own defaults. Use it to give this class different component values.
    void (*defaults)(Object *o);
    // Optional, not inherited: read-only lines shown in this class's inspector section
    void (*describe)(const Object *o, char *buf, int size);
} ClassInfo;

int Scene_RegisterClass(const ClassInfo *ci);    // returns the class id; ci must stay valid
const ClassInfo *Scene_Class(int cls);
int Scene_ClassCount(void);
int Scene_ClassByName(const char *name);         // -1 if unknown
const char *Scene_ClassIcon(int cls);            // resolved through the parent chain
const char *Scene_NodeIcon(int id);              // the first component icon of a Node/Node3D, else its class icon
bool Scene_IsA(int cls, int base);
bool Scene_ClassHasComp(int cls, int type);      // cls or a base class lists the component type

void Scene_SetGroundFunc(float (*height)(float x, float z));   // used for ground snapping
float Scene_GroundHeight(float x, float z);
void Scene_SetExtent(float half);                // world spans [-half, half] on X and Z (batching grid)
float Scene_Extent(void);
void Scene_SetSyncCallback(void (*fn)(void));    // runs at the end of Scene_Sync

int Scene_Capacity(void);                        // number of id slots in use
Object *Scene_Get(int id);                       // NULL if dead / invalid
Object *Scene_Slot(int id);                      // raw slot (may be dead)
int Scene_Create(int cls, int parent);           // new object with its class's components and defaults
void Scene_SetSlot(int id, const Object *o);     // deep copy into slot id (used by undo/redo)
int Scene_Root(void);
int Scene_FindClass(int cls);
int Scene_FindComp(int type);                    // first live object with this component, or -1
int Scene_Children(int id, int *out, int max);   // sorted by order
bool Scene_IsAncestor(int ancestor, int id);
void Scene_Clear(void);
bool Scene_Save(const char *path);               // prefab.c: instances are saved as their prefab path plus overrides
bool Scene_Load(const char *path);               // replaces the scene; ids are renumbered 0..n-1 in file order
const char *Scene_Path(void);                    // the last Scene_Load's file, relative to the data folder; "" after Scene_Clear
void Scene_SetPath(const char *rel);             // e.g. after saving a generated scene, or to put it back
int Scene_Generation(void);                      // goes up at each Scene_Clear (Scene_Load clears too)
void Scene_Sync(void);                           // recompute transforms, rebuild changed geometry
Matrix Scene_World(int id);
Vector3 Scene_WorldPos(int id);
void Scene_SetWorldPos(int id, Vector3 p);       // sets the local position so the world position becomes p (snapping included)
bool Scene_EffectiveVisible(int id);
bool Scene_SnapsToGround(int id);
BoundingBox Scene_LocalBounds(int id);
BoundingBox Scene_SubtreeBounds(int id);         // id and its visible descendants, in id's local space (a prefab instance as a whole)
bool Scene_HasGeometry(int id);
void Scene_Draw(Vector3 camPos, float glow);     // glow 0..1 scales emissive parts
bool Scene_RayPick(Ray r, int *idOut, float *distOut);
int Scene_ChunkRebuilds(void);
int Scene_VertexCount(void);
int Scene_BatchCount(void);
// Instancing: nodes whose only geometry is a Model, 3 or more with the same file, tint, shadow setting
// and mirroring, are drawn as GPU instances of one copy (still or moving) instead of being batched.
// Their Model's LOD setting gives them two simpler copies by distance (on screen size) and leaves them
// out when tiny. bias > 1 keeps the detail farther away; 0 turns LOD and culling off.
void Scene_SetLodBias(float bias);
float Scene_LodBias(void);
void Scene_InstanceStats(int *groups, int *instances, int *drawn);   // groups and members drawn as instances; members the last pass drew                     // batched meshes (draw calls) of static geometry: one per area, material and shadow setting
void Scene_UniqueName(int id);

// ----------------------------------------------------------------------------
// Prefabs (prefab.c): a node and its children saved as a .prefab file (scene format) and placed
// as instances. An instance root stores the file's path; its children ("parts") come from the
// file and are not saved as nodes. The scene saves only what differs from the prefab (the
// overrides), so editing the prefab file updates every instance that did not change that value.
// ----------------------------------------------------------------------------
#define MAX_PREFABS 256
extern const char *const Prefab_Extensions[1];      // ".prefab"

int Prefab_Instantiate(const char *path, int parent);   // new instance under parent; returns its root id, or -1
bool Prefab_Save(int id, const char *path);      // write id and its subtree as a prefab file (path relative to the data folder)
bool Prefab_MakeInstance(int id, const char *path);     // Prefab_Save, then id becomes an instance of the file (its children become parts)
int Prefab_InstanceRoot(int id);                 // the instance root id belongs to (itself for a root), or -1
bool Prefab_IsOverridden(int id, int compType, const PropDesc *p);   // compType -1: a class property
int Prefab_OverrideCount(int root);              // values of the instance that differ from the prefab
void Prefab_Revert(int root);                    // drop every override except the root's name and transform
bool Prefab_Apply(int root);                     // write the instance into its prefab file; every instance updates
void Prefab_Unpack(int root);                    // the instance becomes plain nodes
int Prefab_ReloadAll(void);                      // reread every prefab file and update all instances (keeping overrides); returns how many
int Prefab_PollChanges(void);                    // Prefab_ReloadAll if a prefab file changed on disk (checks once per second); returns how many
bool Prefab_Loaded(const char *path);            // the file could be read
int Prefab_Generation(void);                     // goes up each time prefab files are reread (ReloadAll, PollChanges, Apply, RebuildFrom)
// Instances keep only what differs from their prefab, so a scene put away (the editor's other
// tabs) captures its overrides while the prefab files it was built from are still loaded; after
// the files changed, RebuildFrom gives each instance the new prefab plus its own overrides.
typedef struct PrefabOverrides PrefabOverrides;
PrefabOverrides *Prefab_CaptureOverrides(void);  // every instance of the current scene; NULL if out of memory
int Prefab_RebuildFrom(PrefabOverrides *po);     // rereads the prefab files and rebuilds the captured instances (same scene, same ids); frees po; returns how many
void Prefab_FreeOverrides(PrefabOverrides *po);
// A prefab file has the scene format: Scene_Load opens one as a scene of its own (the prefab's
// root is the scene root) and Prefab_Save(Scene_Root(), path) writes it back.

// ----------------------------------------------------------------------------
// Resources (resource.c): model files loaded once and shared by every node that uses them
//
// Paths are relative to the data folder, e.g. "models/windmill.glb". glTF (.gltf, .glb) and OBJ are
// imported as one static mesh in local space. Material colors, vertex colors and texture
// colors (sampled once per vertex) are baked into vertex colors; the renderer uses no textures.
// A glTF file with a skin (one armature) also keeps its skeleton and animations (ModelSkin), for
// the Animator component (animation.c).
// ----------------------------------------------------------------------------
#define MAX_MODEL_RES 1024
#define ANIM_FPS      60      // animations are sampled into poses at this rate when the file loads
#define ANIM_NAME     32      // longest clip or bone name, terminator included

typedef struct AnimBone {
    char name[ANIM_NAME];
    int parent;                 // bone index, -1 for a root bone
} AnimBone;

typedef struct AnimClip {
    char name[ANIM_NAME];
    int frameCount;             // poses, ANIM_FPS per second (at least 1)
    float duration;             // seconds: (frameCount - 1)/ANIM_FPS
    Transform *poses;           // frameCount*boneCount, model space, frame after frame
} AnimClip;

// The skeleton and animations of a skinned model. Each vertex of ModelRes.mesh has up to 4 bones.
typedef struct ModelSkin {
    int boneCount;
    AnimBone *bones;
    Matrix *bind;               // each bone's bind pose (model space)
    Matrix *invBind;            // and its inverse
    int clipCount;
    AnimClip *clips;
    float *srcPos, *srcNrm;     // per vertex of ModelRes.mesh, before the file's transform (xf)
    float *srcTan;              // and its tangent (xyz; w as in the file)
    unsigned char *joints;      // 4 bone indices per vertex
    float *weights;             // 4 weights per vertex (all 0: the vertex follows no bone)
    Matrix xf;                  // the file's model transform, applied after skinning
} ModelSkin;

#define MODEL_MAX_SLOTS 32      // material slots a model keeps names for
#define SLOT_NAME       64      // longest slot name, terminator included

typedef struct ModelRes {
    char path[OBJ_NAME];        // as requested, relative to the data folder
    bool ok;                    // false: missing or unreadable file (mesh is a placeholder box)
    MeshBuilder mesh;           // all meshes and nodes of the file, flattened, local space
    BoundingBox bounds;
    int meshCount, triangleCount;
    int version;                // goes up each time the file is reloaded
    long modTime;
    ModelSkin *skin;            // NULL: no skeleton
    // Material slots: the file's materials its triangles use, in the order its meshes first use them. A slot's name is the
    // material's name in the file ("Material <n>" when it has none; made unique with " (<n>)").
    int slotCount;
    int slotMat[MODEL_MAX_SLOTS];               // each slot's material id (Mat_Get)
    char slotName[MODEL_MAX_SLOTS][SLOT_NAME];
} ModelRes;
int Res_ModelSlot(const ModelRes *r, const char *name);     // the slot with this name, -1 if none

const ModelRes *Res_Model(const char *path);     // loads on first use; never NULL
int Res_PollChanges(void);                       // reload files changed on disk (checks once per second); returns how many
int Res_ModelCount(void);
const ModelRes *Res_ModelAt(int i);
void Res_Clear(void);                            // free every cached model
// Files in the data folder with one of the extensions (".glb"...), as paths relative to the data folder, sorted; returns the count
int Res_ListFiles(const char *const *exts, int extCount, char out[][OBJ_NAME], int max);
extern const char *const Res_ModelExtensions[3];    // ".glb", ".gltf", ".obj"

// The engine's Model component (COMP_MODEL) and class (CLS_MODEL): a node that shows a model file
#define MODEL_SLOT_OVERRIDES 8  // slots of one model that can each have their own material
#define SLOT_KEY             64 // longest per-slot property key, terminator included
typedef struct SlotOverride {
    char key[SLOT_KEY];         // its property key, "material.<slot name>"
    char slot[SLOT_NAME];       // the slot's name (ModelRes.slotName), also the Inspector row's label
    char path[OBJ_NAME];        // the .mat file, "" for none
} SlotOverride;

typedef struct ModelData {
    char path[OBJ_NAME];        // relative to the data folder
    Color tint;                 // multiplies the model's colors
    bool snap, castShadow;
    bool lod;                   // simpler copies far away, and not drawn when tiny on screen (instanced models)
    char material[OBJ_NAME];    // a .mat file used instead of all of the model file's materials ("": the file's own)
    // Per slot: a .mat file for one of the file's materials, which wins over material. The list follows
    // the model's slots (the first MODEL_SLOT_OVERRIDES of a file with two or more), one Inspector row
    // each, saved under key "material.<slot name>" (letters, digits and '_'); a slot the file no longer
    // has is dropped when the list next follows it.
    int slotOverrideCount;
    SlotOverride slotOverrides[MODEL_SLOT_OVERRIDES];
} ModelData;
#define MODEL_DATA(o) OBJ_COMP(o, COMP_MODEL, ModelData)
// The material a triangle of model r with the file's material fileMat draws with on a node with md:
// its slot's override, else md's material for all slots, else fileMat
int Model_MaterialFor(const ModelData *md, const ModelRes *r, int fileMat);
int Model_MaterialVersion(const ModelData *md);  // goes up when a material md names changes what geometry depends on
unsigned long long Model_OverrideKey(const ModelData *md);  // the same for nodes whose overrides are the same (instancing)

// ----------------------------------------------------------------------------
// Skeletal animation (animation.c): the Animator and BoneAttach components
//
// Animator: on a node with a Model component whose file is skinned (a glTF with an armature), it
// plays the file's animations (clips) and draws the model skinned on the CPU instead of the static
// mesh (picking and bounds still use the rest pose). Playback state is kept per node and is not
// saved: the clip, the time, whether it plays, and a crossfade from the clip before. Outside a
// play session nothing plays unless the host calls Anim_Play (the editor's previews); the node
// then shows its Animator's clip at time 0.
// A play session runs Anim_Begin / Anim_Update / Anim_End (from Script_Begin / Update / End):
// autoplay Animators start their clip, and a script's on_animation_end(self, clip) runs when a
// clip that does not loop reaches its end.
// BoneAttach: the node follows a bone of its parent's skinned model (a sword in a hand). The
// bone's position and rotation apply (not its scale), then the node's own transform.
//
// Lua functions, in the table "anim" (every play session):
//   anim.play(node, clip [, fade [, loop]])   start a clip by name, crossfading over fade seconds
//                                  (default: the Animator's crossfade; loop: the Animator's loop).
//                                  False if the node has no Animator on a skinned model or no such clip.
//   anim.stop(node)                stop and go back to the start of the clip
//   anim.pause(node), anim.resume(node), anim.is_playing(node)
//   anim.clip(node)                the current clip's name, nil if none
//   anim.time(node), anim.set_time(node, t)    seconds into the current clip
//   anim.length(node [, clip])     seconds (default: the current clip); nil if no such clip
//   anim.clips(node), anim.bones(node)         lists of names
//   anim.bone_position(node, bone) the bone's world position, nil if there is no such bone
// Events: named moments of a clip (a footstep, the frame a swing can hit). When the clip's time
// passes one, the node's script gets on_anim_event(self, name, clip). They belong to a model file
// and last for the play session:
//   anim.add_event(node_or_model_path, clip, time, name)     time in seconds into the clip
//   anim.clear_events([node_or_model_path [, clip]])         all of them with no arguments
// Layers 1..3 play other clips over the base clip, on the bones below one bone (an upper-body
// attack while the legs walk) or on all of them, blended by a weight (in each bone's parent space):
//   anim.play_layer(node, layer, clip [, opts])   opts: bone (default: every bone), weight (1),
//                                  fade (0.2 s, in and out), loop (false), speed (1). A clip that does
//                                  not loop fades out at its end and on_animation_end(self, clip) runs.
//   anim.stop_layer(node, layer [, fade])
//   anim.set_layer_weight(node, layer, weight [, seconds])
//   anim.layer_clip(node, layer), anim.layer_time(node, layer)
// Root motion (the Animator's root_motion): the root bone's travel on the ground plane is taken
// out of the pose (the model stays over the node) and, with Apply, moves the node instead (through
// its CharacterController when it has one, so walls stop it); with Script only, scripts read it:
//   anim.root_motion(node)         world-space motion of the last update (vec3)
// Foot IK (the FootIK component, below):
//   anim.foot(node, side)          side "left" or "right": the foot's offset (m, from its animated
//                                  place) and whether ground is under it; nil without foot IK at work
//   anim.hips_offset(node)         how far foot IK moved the hips (m, <= 0)
// anim.machine(node, def) builds a state machine over these (see the script docs): states with a
// clip, transitions on conditions, triggers or the clip's end; it runs as a task of the script.
// The Animator's properties are node.clip, node.anim_speed (read every frame), node.anim_loop,
// node.anim_autoplay, node.crossfade and node.root_motion.
// ----------------------------------------------------------------------------
typedef enum { ROOT_MOTION_OFF, ROOT_MOTION_APPLY, ROOT_MOTION_SCRIPT, ROOT_MOTION_COUNT } RootMotionMode;
typedef struct AnimatorData {
    char clip[OBJ_NAME];        // clip to start with ("" = the file's first clip)
    float speed;                // 1 = as made; 0 freezes it
    bool loop;                  // the starting clip (and anim.play's default) loops
    bool autoplay;              // starts when play starts (or when the node is created while playing)
    float fade;                 // seconds anim.play crossfades over by default
    int rootMotion;             // RootMotionMode
} AnimatorData;
#define ANIMATOR_DATA(o) OBJ_COMP(o, COMP_ANIMATOR, AnimatorData)

typedef struct BoneAttachData {
    char bone[OBJ_NAME];        // bone name in the parent's model
} BoneAttachData;
#define BONE_ATTACH_DATA(o) OBJ_COMP(o, COMP_BONE_ATTACH, BoneAttachData)

// FootIK (foot_ik.c): on a node with an Animator, plants the feet on the ground while the game
// plays. After the animation, a ray goes down under each foot (from foot_step_height above the node's
// origin to reach below it); the foot moves up or down by how far that ground is from the origin,
// the hips go down when a foot needs to reach lower, the knees bend to match, and feet with a foot
// bone tilt to the ground's slope (up to foot_max_slope degrees). The animation's own foot lifts are
// kept on top. Off while a ragdoll is limp or a CharacterController is in the air (it blends out
// and back at speed). The legs are found by bone names as a ragdoll's are (thigh / UpLeg, then the
// shin and foot below it); left_leg, right_leg and hips name the thigh and hip bones instead.
// A leg with no foot bone below its shin ends at the lowest point of the mesh the shin moves.
// The node's own collider, character capsule and ragdoll parts (itself and below) are not ground.
// Its properties are node.foot_ik_weight (0..1, scripts can fade it), node.foot_step_height,
// node.foot_reach, node.foot_speed, node.align_feet, node.foot_max_slope, node.left_leg,
// node.right_leg, node.hips (files that still say step_height / max_slope in a FootIK section load).
typedef struct FootIKData {
    char leftLeg[OBJ_NAME];     // thigh bone of the left leg ("": found by name)
    char rightLeg[OBJ_NAME];
    char hips[OBJ_NAME];        // the bone moved down with everything above the legs ("": found by name)
    float weight;               // 0: the animation alone, 1: full foot IK
    float stepHeight;           // m: how far above the node's origin a foot may stand
    float reach;                // m: how far below it a foot may reach (and the hips go down)
    float speed;                // 1/s: how fast feet and hips follow the ground (0: at once)
    bool alignFeet;             // foot bones tilt to the ground's slope
    float maxSlope;             // degrees: the most a foot tilts
} FootIKData;
#define FOOT_IK_DATA(o) OBJ_COMP(o, COMP_FOOT_IK, FootIKData)
// Node id's foot IK while a session plays: side 0 left, 1 right. The foot's vertical offset (m)
// from its animated place, and whether ground was found under it. False: no FootIK at work.
bool FootIK_Foot(int id, int side, float *offset, bool *grounded);
float FootIK_Hips(int id);                       // m the hips moved (<= 0), 0 if none

int Anim_ClipIndex(const ModelRes *r, const char *name);     // -1 if none (or no skin)
int Anim_BoneIndex(const ModelRes *r, const char *name);     // -1 if none
const ModelRes *Anim_Model(int id);              // the node's skinned model (its Model component), NULL if none
// Playback of node id's Animator; false / nothing if the node has no Animator on a skinned model.
// fade < 0: the Animator's crossfade. clip "" or NULL: the current clip, from the start.
bool Anim_Play(int id, const char *clip, float fade, bool loop);
void Anim_Stop(int id);                          // stops at the start of the clip
void Anim_SetPaused(int id, bool paused);
bool Anim_IsPlaying(int id);
int Anim_Clip(int id);                           // the current clip's index in the skin, -1 if none
float Anim_Time(int id);
void Anim_SetTime(int id, float t);              // clamped to the clip (wrapped if it loops)
#define ANIM_LAYERS 3            // layers 1..ANIM_LAYERS over the base clip
// Plays clip on layer (1..ANIM_LAYERS) over the bones from bone down (NULL or "": every bone),
// fading its weight in to weight over fade seconds. False if no such layer, clip or bone.
bool Anim_PlayLayer(int id, int layer, const char *clip, const char *bone, float weight, float fade, bool loop, float speed);
void Anim_StopLayer(int id, int layer, float fade);              // fades out, then the layer is off
void Anim_SetLayerWeight(int id, int layer, float weight, float seconds);
int Anim_LayerClip(int id, int layer);           // -1: off
float Anim_LayerTime(int id, int layer);
float Anim_LayerWeight(int id, int layer);
// Clip events (on_anim_event): for the model file at path (relative to the data folder)
bool Anim_AddEvent(const char *modelPath, const char *clip, float time, const char *name);
void Anim_ClearEvents(const char *modelPath, const char *clip);  // NULL: every model / every clip
int Anim_EventCount(void);
Vector3 Anim_RootMotion(int id);                 // world-space root motion of the last update
// Bone b of the node's current pose in world space, scale removed; false if no such bone.
// A skinned Model without an Animator gives its rest pose.
bool Anim_BoneWorld(int id, int bone, Matrix *out);
// Bone b of the node's current pose in the node's space, scale removed; false if no such bone
bool Anim_BoneLocal(int id, int bone, Matrix *out);
// Bone b in the node's space with scale removed: in the rest (bind) pose, false if no such bone
bool Anim_BindLocal(int id, int bone, Matrix *out);
// A driven pose over the animation (ragdolls): bones[i] goes to local[i] (in the node's space, scale
// removed, as Anim_BindLocal gives), blended from the animated pose by weight (0..1); the other bones
// keep their animated pose relative to their parent. Needs an Animator. Stays until cleared.
void Anim_SetDrivenPose(int id, const int *bones, const Matrix *local, int count, float weight);
void Anim_ClearDrivenPose(int id);
// Outside a play session, node id (-1: none) shows its model's rest pose instead of its clip (the editor's ragdoll tool)
void Anim_SetRestPreview(int id);
int Anim_RestPreview(void);
void Anim_Begin(void);                           // a session: autoplay Animators start
void Anim_Update(float dt);                      // advance every playing Animator (play sessions; the editor's previews)
void Anim_End(void);                             // forget every playback state: poses go back to time 0
bool Anim_SessionRunning(void);
int Anim_InstanceCount(void);                    // nodes with a playback state

// ----------------------------------------------------------------------------
// Basic nodes (nodes.c): the Shape and Light components and classes, the building blocks of prefabs
// ----------------------------------------------------------------------------
// Shape: a primitive mesh of the given size, centered on the node. Shapes are batched like other
// static geometry, unless they glow: a glowing shape is drawn on its own with an emissive
// material, glow_color*glow at full glow (the glow level passed to Scene_Draw, e.g. at night).
// With a material file, a shape gets box-projected UVs: textures repeat once a meter (times the
// material's tiling), on each face from the axis it faces most.
typedef enum {
    SHAPE_BOX, SHAPE_SPHERE, SHAPE_LOW_SPHERE, SHAPE_CYLINDER, SHAPE_CONE, SHAPE_PYRAMID, SHAPE_KIND_COUNT,
    // Only for Shape_Mesh and build scripts: very low-poly meshes for small details (flower heads, stems)
    SHAPE_TINY_SPHERE = SHAPE_KIND_COUNT, SHAPE_TINY_CYLINDER, SHAPE_MESH_KIND_COUNT
} ShapeKind;
// The shared primitive mesh for kind, and in *xf the transform that makes it size s, centered on the origin
Mesh Shape_Mesh(int kind, Vector3 s, Matrix *xf);
typedef struct ShapeData {
    int kind;                   // ShapeKind
    Vector3 size;               // full extents in meters
    Color color;
    Color glowColor;
    float glow;                 // 0: no glow
    bool castShadow;
    char material[OBJ_NAME];    // a .mat file ("": the default material); Color tints it. Not used while glowing
} ShapeData;
#define SHAPE_DATA(o) OBJ_COMP(o, COMP_SHAPE, ShapeData)

// Light: a point light at the node, or a spot light shining along the node's local -Y.
// Hosts add the scene's lights to an Env with Scene_AddLights.
typedef struct LightData {
    Color color;
    float intensity, range;     // intensity: the engine's scale, or candela with physical units (Environment)
    float spotAngle;            // half-angle of the cone in degrees; 0 = shines in every direction
    bool nightOnly;             // scaled by the night factor passed to Scene_AddLights
} LightData;
#define LIGHT_DATA(o) OBJ_COMP(o, COMP_LIGHT, LightData)

// Prop: scenery settings for a node (put it on the root of a scenery prefab)
typedef struct PropData { bool snap, castShadow; } PropData;    // ground snap, shadow
#define PROP_DATA(o) OBJ_COMP(o, COMP_PROP, PropData)

// Adds the visible Light nodes nearest to center to env, until env has MAX_LIGHTS lights or none
// are left within maxDist. night (0..1) scales lights marked night_only. Returns how many were added.
int Scene_AddLights(Env *env, Vector3 center, float night, float maxDist);

// ----------------------------------------------------------------------------
// Collision (collision.c): the Collider component and queries against it
//
// A Collider is a box, sphere, cylinder or capsule attached to a node. It moves, turns and scales
// with the node. Scene_Sync gathers the colliders of visible nodes; the queries below test
// against what the last Scene_Sync gathered. The ground (Scene_GroundHeight) is not a collider.
// layers: a bit mask of the layers to test (bit n = layer n); 0 tests every layer.
// ignore: a node skipped together with everything below it (a mover's own collider); -1: none.
// ----------------------------------------------------------------------------
typedef enum { COLLIDER_BOX, COLLIDER_SPHERE, COLLIDER_CYLINDER, COLLIDER_CAPSULE, COLLIDER_KIND_COUNT } ColliderKind;
typedef struct ColliderData {
    int kind;                   // ColliderKind
    Vector3 center;             // offset from the node, in its local space
    // Box: full extents. Sphere: diameter size.x. Cylinder and capsule (along the node's local Y
    // axis): diameter size.x, height size.y (a capsule's full length, caps included, at least its
    // diameter). The node's scale applies (a sphere uses its largest axis).
    Vector3 size;
    int layer;                  // 0..31
    bool trigger;               // does not block: only found by Collision_OverlapSphere
    bool enabled;
} ColliderData;
#define COLLIDER_DATA(o) OBJ_COMP(o, COMP_COLLIDER, ColliderData)

typedef struct CollisionHit {
    int id;                     // the node the collider belongs to
    Vector3 point, normal;      // world space; normal points out of the collider
    float distance;             // along the ray
} CollisionHit;

// The first solid collider hit by the ray within maxDist (ray.direction need not be normalized).
// Colliders the ray starts inside are not hit.
bool Collision_Raycast(Ray ray, float maxDist, unsigned layers, int ignore, CollisionHit *hit);
// Nodes whose colliders touch the sphere, triggers included; returns how many (up to max in out)
int Collision_OverlapSphere(Vector3 center, float radius, unsigned layers, int ignore, int *out, int max);
// The sphere moved out of every solid collider it overlaps. *hit (may be NULL) says whether it was
// moved, *normal (may be NULL) the direction it was moved in (0 if it was not).
Vector3 Collision_PushSphere(Vector3 center, float radius, unsigned layers, int ignore, bool *hit, Vector3 *normal);
// The same for an upright capsule standing at feet (its lowest point), for characters. A normal
// with y above about 0.7 means it stands on something.
Vector3 Collision_PushCapsule(Vector3 feet, float radius, float height, unsigned layers, int ignore, bool *hit, Vector3 *normal);
int Collision_ColliderCount(void);           // colliders gathered by the last Scene_Sync (enabled, visible)
// The node's collider as line segments in world space, for drawing it: pairs of points in out
// (up to max points). Returns the number of points, 0 if the node has no collider.
int Collision_Wireframe(int id, Vector3 *out, int max);
// Sets the node's collider to enclose the node's geometry and its children's (Scene_SubtreeBounds).
// False if the node has no collider or nothing to enclose.
bool Collision_FitToGeometry(int id);

// ----------------------------------------------------------------------------
// Physics (physics.c): rigid bodies simulated with Box3D (third_party/box3d)
//
// A node with a RigidBody component is a body. Its shapes are the Colliders of the node and of
// the nodes below it that have no RigidBody of their own, at their place relative to the node
// (box, sphere, cylinder and capsule; the node's scale applies, as for the collision queries).
//   Dynamic: moved by gravity, forces and collisions; physics writes the node's position and
//   rotation (it does not snap to the ground while physics runs). Setting the node's position or
//   rotation from a script teleports the body.
//   Kinematic: moved by the game (scripts, animation); it pushes dynamic bodies and is not pushed.
//   Static: never moves.
// Colliders on nodes with no RigidBody above them are static bodies; one that the game moves
// becomes kinematic on its own, so a scripted character with a Collider pushes dynamic bodies.
// Trigger colliders are sensors: they report what enters and leaves (Lua on_trigger_enter /
// on_trigger_exit) and block nothing. Every visible Terrain is solid ground; without a Terrain,
// the ground (Scene_GroundHeight) is solid over the scene's extent.
// Physics runs with the play session: Script_Begin starts it, Script_Update steps it after the
// scripts' on_update (fixed steps of PHYSICS_STEP seconds, with the nodes moved smoothly in between),
// and Script_End removes every body. Bodies are made for the scene as it was at the last Scene_Sync;
// nodes created while playing get their bodies one frame later. Changing a Collider or a RigidBody's
// properties while playing takes effect the next time play starts (except what the physics Lua
// functions change). Gravity comes from project.ini (gravity = 0 -9.81 0).
// ----------------------------------------------------------------------------
#define PHYSICS_STEP      (1.0f/60.0f)
#define PHYSICS_SUBSTEPS  4

typedef enum { BODY_DYNAMIC, BODY_KINEMATIC, BODY_STATIC, BODY_TYPE_COUNT } BodyType;
typedef struct RigidBodyData {
    int type;                   // BodyType
    float mass;                 // kg (dynamic); the shapes share it by volume
    float friction;             // 0 = ice, about 0.6 = rubber on concrete
    float bounciness;           // restitution: 0 = no bounce, 1 = bounces back fully
    float linearDamping, angularDamping;    // slows the body down (0 = no air resistance)
    float gravityScale;         // 1 = normal gravity, 0 = floats
    bool lockRotation;          // never tips over (e.g. a capsule-shaped character)
    bool continuous;            // fast mover: checked against other dynamic bodies between steps (bullets)
    bool startAsleep;           // stays still until something touches it
} RigidBodyData;
#define RIGIDBODY_DATA(o) OBJ_COMP(o, COMP_RIGIDBODY, RigidBodyData)

void Physics_Begin(void);                        // build the bodies of the scene (Script_Begin)
void Physics_Update(float dt);                   // step, move nodes, report contacts to scripts (Script_Update)
void Physics_End(void);                          // remove every body (Script_End)
bool Physics_Running(void);
bool Physics_HasBody(int id);                    // id is a body (a RigidBody node, or a static collider's node)
bool Physics_Owns(int id);                       // physics moves this node now (a dynamic body)
int Physics_BodyOf(int id);                      // the node whose body id's collider belongs to (itself or an ancestor), -1: none
int Physics_BodyType(int id);                    // the body's BodyType now, -1: no body
int Physics_BodyCount(void);
// Velocities, forces and impulses in world units (m/s, N, N*s); ignored for nodes without a dynamic body
Vector3 Physics_Velocity(int id);
void Physics_SetVelocity(int id, Vector3 v);
Vector3 Physics_AngularVelocity(int id);         // radians per second around each world axis
void Physics_SetAngularVelocity(int id, Vector3 w);
void Physics_ApplyForce(int id, Vector3 force, const Vector3 *point);     // point NULL: at the center of mass
void Physics_ApplyImpulse(int id, Vector3 impulse, const Vector3 *point);
void Physics_ApplyTorque(int id, Vector3 torque);
void Physics_ApplyAngularImpulse(int id, Vector3 impulse);
float Physics_Mass(int id);                      // kg; 0 if not dynamic
bool Physics_IsAwake(int id);
void Physics_Wake(int id);
BoundingBox Physics_Bounds(int id);              // world bounds of the body's shapes (empty box if none)
void Physics_SetGravity(Vector3 g);
Vector3 Physics_Gravity(void);
// Pushes dynamic bodies within radius of center away from it (impulse at the center, fading to 0 at radius)
void Physics_Explode(Vector3 center, float radius, float impulse);
// The first solid shape the ray hits within maxDist (layers as for collision queries; 0: every layer).
// Unlike Collision_Raycast this sees the ground too (hit->id is the Terrain node, or -1 for the ground).
bool Physics_Raycast(Ray ray, float maxDist, unsigned layers, CollisionHit *hit);
// The same, skipping the node ignore and everything below it (-1: none)
bool Physics_RaycastEx(Ray ray, float maxDist, unsigned layers, int ignore, CollisionHit *hit);

// Shape queries against the physics world (bodies, static colliders and the ground; triggers are
// not found). For hitboxes, sweeps and line-of-sight checks with thickness. A capsule stands along
// its local Y axis with height its full length (at least 2*radius); a box has full extents size.
// rotation: degrees, applied like a node's (Y, then X, then Z).
typedef enum { QSHAPE_SPHERE, QSHAPE_CAPSULE, QSHAPE_BOX } QueryShapeKind;
typedef struct QueryShape {
    int kind;                   // QueryShapeKind
    float radius, height;       // sphere, capsule
    Vector3 size;               // box
    Vector3 rotation;           // capsule, box
} QueryShape;
// The first solid shape the shape hits moving from from to to. hit->distance is along the way
// (0 when it starts overlapping something); hit->id -1: the ground.
bool Physics_ShapeCast(const QueryShape *shape, Vector3 from, Vector3 to, unsigned layers, int ignore, CollisionHit *hit);
// Nodes whose solid shapes overlap the shape centered at center (each once; -1 for the ground);
// returns how many (up to max in out)
int Physics_Overlap(const QueryShape *shape, Vector3 center, unsigned layers, int ignore, int *out, int max);

// ----------------------------------------------------------------------------
// Joints (joints.c): the Joint component
//
// A Joint ties the body of its node (the nearest RigidBody at or above it, so a body can have
// several joints on child nodes) to the body of the node named connect_to (the nearest body at or
// above that node: a RigidBody, a static Collider, a Terrain or a CharacterController), or to a
// fixed point in the world when connect_to is empty. The pivot is the joint node's origin plus
// anchor (in the node's space); axis is one of the node's local axes. The two bodies stay as they
// were placed in the editor: that pose is the joint's rest (angle and slide 0).
//   Fixed:    welds the bodies together (a spring makes it bendy).
//   Hinge:    turns around the axis (doors, wheels, levers); limits in degrees.
//   Ball:     turns freely around the pivot (ragdoll shoulders, chains); the limit is a cone
//             around the axis of limit_max degrees; the twist limit keeps the turn around the
//             axis itself between twist_min and twist_max degrees (a forearm that cannot spin).
//   Slider:   slides along the axis without turning (pistons, lifts); limits in world units.
//   Distance: a rope from the joint node's origin to the pivot, which the other body (or the
//             world) holds where it was placed (ropes, springs): length 0 keeps the length as
//             placed; with a limit the length stays between limit_min and limit_max (a slack rope).
// The motor drives the hinge (degrees/s), slider or distance (units/s) up to motor_strength
// (N*m or N), and holds a ball still up to motor_strength (friction; motor_speed is not used); the spring pulls toward spring_target (hinge: degrees, slider: units; ball and
// fixed: back to the rest pose; distance: makes the length springy). The spring works on the
// body's own inertia, so a body hinged far from its center swings softer than spring_hertz says:
// raise the damping for it. A joint pulled harder than
// break_force (N, and N*m of twisting; 0: never) breaks: on_joint_break(other) runs on the joint
// node's script. Joints are made when play starts, a frame after the bodies of nodes created while
// playing. Scripts can change the limits, motor, spring and length while playing (node.motor_speed
// = 90); the other properties take effect the next time play starts.
//
// Lua functions, in the table "physics" (play sessions):
//   physics.joint_value(node)      hinge: angle in degrees; slider: slide; distance: length;
//                                  ball: angle from the axis in degrees; nil without a joint
//   physics.joint_twist(node)      ball: the twist around the axis in degrees (0 for other types)
//   physics.joint_force(node)      the force holding it together (N), 0 without a joint
//   physics.joint_active(node)     the node's joint is holding (made, not broken)
//   physics.break_joint(node)      breaks it now (no on_joint_break)
// ----------------------------------------------------------------------------
typedef enum { JOINT_FIXED, JOINT_HINGE, JOINT_BALL, JOINT_SLIDER, JOINT_DISTANCE, JOINT_TYPE_COUNT } JointType;
typedef struct JointData {
    int type;                   // JointType
    char connectTo[OBJ_NAME];   // name of the node whose body it ties to ("" = the world)
    Vector3 anchor;             // the pivot, from the node's origin in its space
    int axis;                   // 0 X, 1 Y, 2 Z of the node
    bool collide;               // the two bodies still collide with each other
    bool useLimit;
    float limitMin, limitMax;   // degrees (hinge, ball: limitMax is the cone) or world units
    bool useMotor;
    float motorSpeed;           // degrees/s or units/s
    float motorStrength;        // most torque (N*m) or force (N) the motor uses
    bool useSpring;
    float springHertz;          // stiffness: oscillations per second
    float springDamping;        // 0 bounces forever, 1 settles without overshoot
    float springTarget;         // hinge: degrees; slider: units
    float length;               // distance: rest length (0 = as placed)
    float breakForce;           // N (0 = unbreakable)
    bool useTwist;              // ball: limit the twist around the axis
    float twistMin, twistMax;   // degrees
} JointData;
#define JOINT_DATA(o) OBJ_COMP(o, COMP_JOINT, JointData)

// The node named name nearest to node from in the tree (the closest common ancestor wins), so each
// copy of a prefab connects to its own nodes; -1 if none. Joint_FindNamed: the first in the scene.
int Joint_FindNear(int from, const char *name);
bool Physics_JointActive(int id);                // node id's joint is made and holding
float Physics_JointValue(int id);                // see physics.joint_value (0 without a joint)
float Physics_JointForce(int id);                // N
float Physics_JointTwist(int id);                // ball: degrees of twist around the axis
void Physics_BreakJoint(int id);
int Physics_JointCount(void);                    // joints holding now
// The joint's pivot in world space and the world direction of its axis (for drawing it); false if
// the node has no Joint
bool Joint_Frame(int id, Vector3 *pivot, Vector3 *axis);
int Joint_FindNamed(const char *name);           // the first node with this name, -1: none (or "")

// ----------------------------------------------------------------------------
// Ragdolls (ragdoll.c): the Ragdoll and RagdollBone components
//
// A Ragdoll goes on a node with a skinned Model and an Animator. Its body parts are child nodes
// with a RagdollBone (which bone), a RigidBody and a Collider (usually a capsule), and a Joint to
// the part above (connect_to: its name). A part follows its bone: its own position and rotation
// place it relative to the bone, so moving or turning it in the editor fixes where it sits. While
// the game plays the parts are kinematic bodies that follow the animation (hitboxes that push
// dynamic bodies). When the ragdoll goes limp they become dynamic, keeping the speed the animation
// gave them, and each simulated bone follows its part; the other bones (fingers, a neck) keep their
// animated pose relative to the nearest simulated bone above them. Going back to the animation
// blends from the ragdoll's last pose over blend_time seconds.
// A part's Joint is measured from the model's rest pose (its bind pose, not the clip that plays):
// hinge angle 0 and the centre of a ball's cone are the rest pose, which is what the editor shows
// while a ragdoll or one of its parts is selected. Parts of one ragdoll do not collide with each
// other unless self_collide is on (joined parts never do). While it is limp its own bodies are
// switched off: its CharacterController and a Collider on the model node (a standing hitbox).
// The editor builds the parts from the skeleton (Ragdoll_Build: pelvis, spine, head, arms, hands,
// legs and feet, found by bone names such as hips, spine, head, LeftArm / upperarm_l / arm.L,
// thigh / UpLeg, with their children as forearms, hands, shins and feet), sizes each shape from
// the vertices its bones move (Ragdoll_FitPart), shrinks parts that overlap at rest
// (Ragdoll_FixOverlaps) and copies a part to the other side (Ragdoll_Mirror).
//
// Lua functions, in the table "ragdoll" (play sessions):
//   ragdoll.enable(node)           goes limp (false if the node has no ragdoll with bodies)
//   ragdoll.disable(node [, blend])    back to the animation, blending over blend seconds
//                                  (default: the Ragdoll's blend_time)
//   ragdoll.is_limp(node)
//   ragdoll.part(node, bone)       the part node of a bone (for physics.apply_impulse...), nil if none
//   ragdoll.parts(node)            a list of the part nodes
//   ragdoll.hit(node, point, impulse)  goes limp and pushes the part nearest to point at point;
//                                  returns that part
// ----------------------------------------------------------------------------
typedef struct RagdollData {
    bool startLimp;             // limp from the start of play (or from when the node is made)
    float blendTime;            // seconds ragdoll.disable blends back to the animation over by default
    bool selfCollide;           // parts that are not joined collide with each other
    float mass;                 // kg Ragdoll_Build shares out between the parts (each RigidBody keeps its own)
    float friction;             // N*m: the joints' friction (their motor held at speed 0), set by Ragdoll_Build
} RagdollData;
#define RAGDOLL_DATA(o) OBJ_COMP(o, COMP_RAGDOLL, RagdollData)

typedef struct RagdollBoneData {
    char bone[OBJ_NAME];        // bone name in the parent's model
} RagdollBoneData;
#define RAGDOLL_BONE_DATA(o) OBJ_COMP(o, COMP_RAGDOLL_BONE, RagdollBoneData)

bool Ragdoll_Enable(int id);                     // while playing: go limp; false if id has no ragdoll with bodies
void Ragdoll_Disable(int id, float blend);       // back to the animation over blend seconds (< 0: the Ragdoll's blend_time)
bool Ragdoll_IsLimp(int id);
int Ragdoll_Parts(int id, int *out, int max);    // the part nodes (children with a RagdollBone)
int Ragdoll_PartFor(int id, const char *bone);   // the part of a bone, -1: none
// Editing (the editor's ragdoll tool). Each changes the scene; the caller records undo.
int Ragdoll_Build(int id);                       // replaces the node's parts with ones made from its skeleton; returns how many
void Ragdoll_Clear(int id);                      // deletes the node's parts
bool Ragdoll_FitPart(int part);                  // sizes the part's collider to the vertices its bones move; false if none
int Ragdoll_Overlaps(int id, int *pairs, int maxPairs);  // parts that overlap at rest and are not joined: pairs of ids; returns how many
int Ragdoll_FixOverlaps(int id);                 // shrinks parts until none overlap; returns how many pairs did
int Ragdoll_Mirror(int part);                    // copies the part to the bone on the other side (made if missing); its id, -1 if none
int Ragdoll_AddChildPart(int part);              // a part for the bone below the part's bone; its id, -1 if none

// ----------------------------------------------------------------------------
// Character controller (character.c): the CharacterController component
//
// An upright capsule standing on the node's origin that scripts move with Character_Move (Lua
// character.move): it slides along walls, walks up and down slopes up to max_slope, climbs ledges
// up to step_height, stays on the ground over small drops (ground_snap), rides moving platforms
// (the node it stands on: its motion and turning carry the character) and shoves dynamic bodies.
// It collides with what its layer's list in project.ini allows; scripts own its velocity and
// gravity (while standing, downward motion is ignored and ground_snap keeps it on the ground).
// While playing it is also a kinematic capsule in the physics world, so raycasts, shape queries
// and hitboxes find it and dynamic bodies bump into it. Outside a play session (or with no
// physics), Character_Move just moves the node.
//
// Lua functions, in the table "character" (play sessions):
//   character.move(node, delta)    move by delta (a vec3, world units); returns the motion made
//   character.grounded(node)       standing on walkable ground after the last move
//   character.ground_normal(node)  the ground's normal (0,1,0 in the air)
//   character.ground(node)         the node stood on, nil for none or the terrain/ground
//   character.hit_wall(node), character.hit_ceiling(node)     during the last move
// ----------------------------------------------------------------------------
typedef struct CharacterData {
    float radius, height;       // the capsule; height is its full length
    float stepHeight;           // ledges up to this high are climbed
    float maxSlope;             // degrees: steeper ground is a wall
    float snap;                 // follows the ground down drops up to this far while standing
    float push;                 // how hard it shoves dynamic bodies (kg/s: impulse per metre moved into them)
    int layer;                  // its collision layer, 0..31
} CharacterData;
#define CHARACTER_DATA(o) OBJ_COMP(o, COMP_CHARACTER, CharacterData)

Vector3 Character_Move(int id, Vector3 delta);   // returns the motion made
bool Character_Grounded(int id);
Vector3 Character_GroundNormal(int id);
int Character_Ground(int id);                    // node id, -1: none (or the ground)
bool Character_HitWall(int id);
bool Character_HitCeiling(int id);

// ----------------------------------------------------------------------------
// Audio (audio.c): the AudioSource component and sound playback
//
// A program opens the audio device once with Audio_Init (after InitWindow); without a device every
// other audio function does nothing, so tests and tools can skip it. Sounds play only during a
// play session: Script_Begin starts the session's audio, Script_Update updates it (sources with
// autoplay start on their first update) and Script_End stops every sound.
// A spatial source is louder near the listener (silent beyond its range) and panned left or right;
// the host moves the listener with Audio_SetListener (Play_Update puts it at the camera).
// Sound files (.wav, .ogg, .mp3, .flac) are relative to the data folder and loaded once.
// ----------------------------------------------------------------------------
typedef struct AudioData {
    char path[OBJ_NAME];        // sound file relative to the data folder, e.g. "sounds/engine.ogg"
    float volume;               // 0..1
    float pitch;                // 1 = as recorded
    bool loop;
    bool autoplay;              // starts when play starts (or when the node is created while playing)
    bool spatial;
    float range;                // spatial: meters from the listener at which it fades out
    bool stream;                // streamed from the file while it plays (long music); else decoded into memory
    char bus[OBJ_NAME];         // the audio bus it plays through; "": master
} AudioData;
#define AUDIO_DATA(o) OBJ_COMP(o, COMP_AUDIO, AudioData)
extern const char *const Audio_Extensions[4];   // ".wav", ".ogg", ".mp3", ".flac"

void Audio_Init(void);                           // opens the audio device; does nothing if it is open
void Audio_Shutdown(void);                       // frees every sound and closes the device
bool Audio_Ready(void);                          // the device is open
void Audio_SetMasterVolume(float v);             // 0..1, every sound
void Audio_SetListener(Vector3 pos, Vector3 forward);   // up is +Y
void Audio_Begin(void);                          // start the play session's audio (Script_Begin)
void Audio_Update(void);                         // autoplay, follow nodes, end sounds of deleted nodes (Script_Update)
void Audio_End(void);                            // stop every sound (Script_End)
// The node's AudioSource. Play restarts it from the beginning, or resumes it if it is paused.
// False if the node has none, its file cannot be loaded, there is no device or no session.
bool Audio_Play(int id);
void Audio_Stop(int id);
void Audio_Pause(int id);
bool Audio_IsPlaying(int id);
// Plays a sound file once, not tied to a node (at: a world position for a spatial sound, NULL: not
// spatial; range as in AudioData). False if it cannot be played.
bool Audio_PlayOneShot(const char *path, float volume, float pitch, const Vector3 *at, float range);
bool Audio_PlayOneShotOn(const char *path, int bus, float volume, float pitch, const Vector3 *at, float range);
bool Audio_SoundLoaded(const char *path);        // the file is loaded and playable (loads it on first use)

// ----------------------------------------------------------------------------
// Audio buses and effects (audio_mix.c)
//
// Every sound plays through a bus; a bus has a volume, can be muted, runs up to AUDIO_MAX_EFFECTS
// effects in order, and feeds its parent bus, up to "master" (bus 0), which feeds the speakers.
// A sound's volume and pan apply before its bus; a bus's effects before its volume. Buses are
// defined in project.ini, one a line, items separated by commas:
//   [audio]
//   music = volume 0.8
//   sfx = compressor threshold=-18 ratio=3
//   ambience = parent sfx, lowpass cutoff=4000, reverb room=0.7 wet=0.25
//   master = compressor
// Items: parent <bus> (default master), volume <0..4>, muted, or an effect name followed by its
// parameters as name=value. Effects and their parameters (defaults in brackets):
//   lowpass, highpass  cutoff [1000 / 200] Hz, q [0.707]
//   reverb             room [0.5], damp [0.5], wet [0.3], dry [1], width [1] (all 0..1)
// (an effect followed by "bypassed" is skipped until a script or the editor turns it back on)
//   delay              time [0.3] s (up to 2), feedback [0.35] (0..0.95), wet [0.3], dry [1]
//   distortion         drive [4] (1..50), mix [1]
//   compressor         threshold [-12] dB, ratio [4], attack [0.01] s, release [0.15] s, makeup [0] dB
// Project_Load sets the buses up again from project.ini (Audio_ResetBuses), so changes scripts made
// last only until the next load. Bus state works without an audio device (nothing is heard).
//
// Lua functions, in the table "audio" (bus: a bus name, "master" when nil):
//   audio.buses()                          the bus names, master first
//   audio.add_bus(name [, parent])         makes a bus (or moves an existing one under parent)
//   audio.set_bus_volume(bus, v [, secs])  0..4, fading over secs; audio.bus_volume(bus)
//   audio.set_bus_muted(bus, muted)        audio.bus_muted(bus)
//   audio.bus_level(bus)                   the bus's recent peak level (0..1+), for meters
//   audio.add_effect(bus, type [, {param = value}])   -> its index (1-based)
//   audio.set_effect(bus, i, {param = value}) or (bus, i, param, value)
//   audio.effect(bus, i [, param])         a value, or the type name and a table of every param
//   audio.bypass_effect(bus, i [, on])     skips the effect (on: true when nil)
//   audio.remove_effect(bus, i)
//   audio.play_sound(path [, volume, pitch, bus]) / play_sound_at(path, pos [, volume, pitch, range, bus])
// ----------------------------------------------------------------------------
#define AUDIO_MAX_BUSES 16
#define AUDIO_MAX_EFFECTS 4
#define AUDIO_EFFECT_PARAMS 6
typedef enum { AUDIO_FX_NONE, AUDIO_FX_LOWPASS, AUDIO_FX_HIGHPASS, AUDIO_FX_REVERB, AUDIO_FX_DELAY,
               AUDIO_FX_DISTORTION, AUDIO_FX_COMPRESSOR, AUDIO_FX_TYPES } AudioEffectType;
extern const char *const Audio_EffectNames[AUDIO_FX_TYPES];     // "none", "lowpass", ...

int Audio_BusCount(void);
const char *Audio_BusName(int bus);              // NULL if there is none
int Audio_BusIndex(const char *name);            // "" and "master": 0; -1 if there is none
int Audio_BusParent(int bus);                    // -1 for master
int Audio_AddBus(const char *name, int parent);  // the bus (an existing one of that name), -1 if full
bool Audio_SetBusParent(int bus, int parent);    // false for master, or if it would make a loop
void Audio_SetBusVolume(int bus, float volume, float seconds);   // 0..4; seconds > 0 fades
float Audio_BusVolume(int bus);                  // the volume it is at, or fading to
void Audio_SetBusMuted(int bus, bool muted);
bool Audio_BusMuted(int bus);
float Audio_BusLevel(int bus);                   // recent peak of what the bus sends on
int Audio_AddEffect(int bus, int type);          // its slot (0..), -1 if the bus is full; parameters at defaults
void Audio_RemoveEffect(int bus, int slot);      // empties the slot (other effects keep theirs)
int Audio_EffectType(int bus, int slot);         // AUDIO_FX_NONE for an empty slot
void Audio_SetEffectBypass(int bus, int slot, bool bypass);
bool Audio_EffectBypassed(int bus, int slot);
int Audio_EffectParamIndex(int type, const char *name);   // -1 if the type has no such parameter
const char *Audio_EffectParamName(int type, int p);       // NULL past the last
bool Audio_EffectParamInfo(int type, int p, float *def, float *mn, float *mx);   // false past the last
bool Audio_SetEffectParam(int bus, int slot, const char *name, float v);   // clamped; false if unknown
float Audio_EffectParam(int bus, int slot, const char *name);
// One project.ini [audio] line's items applied to a bus; false (and why in err) if one is wrong
bool Audio_ApplyBusSpec(int bus, const char *spec, char *err, int errSize);
void Audio_ClearBusDefs(void);                   // forget project.ini's buses (Project_Load)
void Audio_DefineBus(const char *name, const char *spec);   // a project.ini [audio] line
void Audio_ResetBuses(void);                     // master alone, then the defined buses
// The buses as they are now, as [audio] lines ("name = spec", only values that differ from the
// defaults; master only if it differs). Returns the length.
int Audio_BusesToText(char *buf, int size);
void Audio_SetBuses(const char *text);           // [audio] lines become the definitions, then Audio_ResetBuses
int Audio_SampleRate(void);                      // the mixer's rate (the device's; 48000 without one)
// Offline mixing for tests: a voice slot's frames (stereo float, count frames) into its bus (they
// are zeroed), then every bus into out. Real playback does this on the audio thread.
void Audio_MixVoice(int voice, float *frames, int count);
void Audio_MixOutput(float *frames, int count);

// ----------------------------------------------------------------------------
// Particles (particles.c): the ParticleEmitter component and the Particles class
//
// An emitter sends out camera-facing quads (raylib billboards) along the node's +Y axis, within
// Spread degrees of it, from a point, a sphere or a box (Shape Size: the sphere's radii or the box's
// half sizes). Each particle lives Lifetime seconds, falls with Gravity (world units/s^2, e.g.
// 0 -9.8 0), slows with Drag, and goes from its start size, color and opacity to its end ones.
// Additive blending suits glowing things (fire, sparks), alpha blending smoke and dust. Without a
// Texture each particle is a soft round dot. With Local Space on, particles move with the node.
// Running state is kept per node and is not saved. A play session runs Particles_Begin / Update /
// End (from Script_Begin / Update / End): emitters with Play On Start start on their first update.
// Outside a session (the editor) every emitter runs as a preview when the host calls
// Particles_Update. Hidden emitters emit nothing; the host draws with Particles_Draw after the
// opaque scene (Play_RenderView does).
//
// Lua functions, in the table "particles" (every play session):
//   particles.play(node)           start emitting from the beginning of a cycle (with its Burst)
//   particles.stop(node)           stop emitting; particles already out live on
//   particles.clear(node)          remove every particle at once
//   particles.burst(node [, n])    emit n particles now (default: the emitter's Burst); returns how many
//   particles.is_playing(node), particles.count(node)
// Its properties are node.rate, node.burst, node.speed, node.start_color... (read every frame).
// ----------------------------------------------------------------------------
#define PARTICLES_MAX 4096          // most particles one emitter can hold
enum { PARTICLE_SHAPE_POINT, PARTICLE_SHAPE_SPHERE, PARTICLE_SHAPE_BOX, PARTICLE_SHAPE_COUNT };
enum { PARTICLE_BLEND_ADDITIVE, PARTICLE_BLEND_ALPHA, PARTICLE_BLEND_COUNT };
typedef struct ParticleData {
    bool autoplay;              // starts when play starts (or when the node is created while playing)
    bool loop;                  // cycles of Duration seconds forever; else stops emitting after one
    float duration;             // seconds of one cycle
    float rate;                 // particles per second while emitting
    int burst;                  // particles emitted at once at the start of each cycle
    int maxParticles;           // alive at once (1..PARTICLES_MAX); new ones wait for room
    float lifetime, lifetimeVar;    // seconds, plus or minus a random amount up to lifetimeVar
    int shape;                  // PARTICLE_SHAPE_*
    Vector3 extent;             // sphere radii or box half sizes (node space)
    float speed, speedVar;      // units per second
    float spread;               // degrees from the node's +Y axis (180: every direction)
    Vector3 gravity;            // acceleration in world space
    float drag;                 // 0: none; higher slows particles faster
    float startSize, endSize;   // world units
    Color startColor, endColor; // their alpha is not used: see startAlpha, endAlpha
    float startAlpha, endAlpha; // opacity 0..1
    bool randomRotation;        // each particle starts at a random angle
    float spin, spinVar;        // degrees per second
    int blend;                  // PARTICLE_BLEND_*
    char texture[OBJ_NAME];     // image relative to the data folder; "" = a soft round dot
    bool localSpace;            // particles move with the node after leaving it
} ParticleData;
#define PARTICLE_DATA(o) OBJ_COMP(o, COMP_PARTICLES, ParticleData)
extern const char *const Particles_TextureExtensions[2];     // ".png", ".jpg"

void Particles_Defaults(ParticleData *d);        // the values a new ParticleEmitter starts with
void Particles_Begin(void);                      // a session: every emitter starts over (Script_Begin)
void Particles_Update(float dt);                 // emit and move (play sessions; the editor's previews)
void Particles_End(void);                        // forget every emitter's particles (Script_End)
bool Particles_SessionRunning(void);
void Particles_Draw(Camera3D cam);               // inside Render_MainBegin / End, after the opaque scene
// Control of node id's emitter; nothing / false / 0 if the node has no ParticleEmitter
bool Particles_Play(int id);                     // start a cycle (and its burst), even if Play On Start is off
void Particles_Stop(int id);                     // stop emitting; particles already out live on
void Particles_Clear(int id);                    // remove its particles
int Particles_Burst(int id, int n);              // emit n now; returns how many fit
bool Particles_IsPlaying(int id);
int Particles_Count(int id);                     // particles alive
BoundingBox Particles_Bounds(int id);            // world box around their centers (empty box if none)
int Particles_Total(void);                       // particles alive in every emitter

// ----------------------------------------------------------------------------
// Scripting (script*.c): Lua 5.5 scripts attached to nodes with the Script component
//
// A play session (Script_Begin .. Script_End) has its own Lua state. Each node with a Script
// component gets a self table and the functions its file defines are called on it:
// on_start(self), on_update(self, dt), on_stop(self), on_reload(self), and on_hud(self, width,
// height) while the host draws the HUD (Script_DrawHud). The Lua API (scene, node, vec3, color,
// input, audio, time, log, hud) is described in docs/scripting.html.
// The host calls Script_Begin when play starts, Script_Update every frame, then Scene_Sync.
//
// Parameters: a file's `params` table (as in build scripts) declares properties of the nodes it
// is on, read and written in Lua as node.<name>. They are edited in the Inspector and saved,
// except entries marked runtime = true: those are live state that other scripts can read (a
// car's speed), reset to the default when the scene loads. The file's top level runs in the
// editor to read params, without the game's tables (scene, input...): use those in functions.
// ----------------------------------------------------------------------------
struct lua_State;                                   // from lua.h
typedef int (*ScriptFn)(struct lua_State *L);       // a lua_CFunction

#define PROC_MAX_PARAMS 16
#define PROC_PARAM_KEY  20
typedef struct ProcParam {      // a parameter declared by a script's or build script's params table
    char key[PROC_PARAM_KEY];
    int type;                   // PT_FLOAT, PT_INT, PT_BOOL, PT_VEC3 or PT_COLOR
    union { float f; int i; bool b; Vector3 v; Color c; } value;
} ProcParam;

typedef struct ScriptData {
    char path[OBJ_NAME];        // .lua file relative to the data folder, e.g. "scripts/spin.lua"
    int paramCount;
    ProcParam params[PROC_MAX_PARAMS];   // in the order the file declares them
} ScriptData;
#define SCRIPT_DATA(o) OBJ_COMP(o, COMP_SCRIPT, ScriptData)
extern const char *const Script_Extensions[1];      // ".lua"

void Script_Begin(void);                     // start a session (ends a running one first)
void Script_Update(float dt, bool input);    // start new scripts, call on_update, reload changed files; input = keys reach scripts
void Script_End(void);                       // call on_stop, close the Lua state
void Script_DrawHud(Rectangle view);         // call on_hud: scripts draw 2D with the hud table, in view's coordinates
bool Script_Running(void);
int Script_InstanceCount(void);              // scripted nodes in the running session
// Add a C function to a Lua table (created if needed) in every session, e.g. ("game", "player_position", fn).
// Call at startup, before Script_Begin. Up to 64 functions.
void Script_AddFunction(const char *table, const char *name, ScriptFn fn);
void Script_SetLogFunc(void (*fn)(int level, const char *text));   // LOG_INFO, LOG_WARNING or LOG_ERROR; default TraceLog
const char *Script_LastError(float *secondsAgo);    // the latest script error, "" if none this session
bool Script_NewFile(const char *path);       // write a starter script; false if the file exists or cannot be written
bool Script_NewBuildFile(const char *path);  // write a starter build script (for ProceduralMesh)
// Runs a world generator: a Lua file with a generate() function that builds the scene with the
// scene API (scene.create, scene.instantiate, scene.sync...), with a larger instruction budget than
// node scripts. Errors are reported like script errors. Returns false on an error.
bool Script_RunGenerator(const char *path);

// Tasks and tweens (script_tasks.c): Lua coroutines the session resumes each update, after on_update.
//   task.start(fn, ...)       runs fn(...) now, until it waits; returns a task handle
//   wait(seconds)             inside a task: pauses for game seconds (time scale applies)
//   wait(handle)              until a task or tween is done;  wait() / wait_frames(n): the next update(s)
//   wait_real(seconds)        real seconds (ignores the time scale: hit-stop, pause screens)
//   wait_until(fn)            until fn() returns true (checked once per update)
//   after(seconds, fn), every(seconds, fn)    timers (game seconds); return handles
//   tween(target, key, to, seconds [, ease])  eases target[key] (a number, vec3 or color) to `to`
//   handle:cancel(), handle:done()            stop it; whether it finished or was stopped
//   ease.<name>(t)            the easing curves: linear, in_quad, out_quad, in_out_quad, in_cubic, out_cubic,
//                             in_out_cubic, in_sine, out_sine, in_out_sine, out_back, out_elastic, out_bounce
// A task started inside a node's hook belongs to that node (and stops with it, or when its script
// stops on an error); task.start from a layout script or the top level belongs to no node. Tasks
// of a node run on that node's time (Time_NodeScale). An error stops the task and is reported.
int Script_TaskCount(void);                  // tasks and tweens alive in the session

// ----------------------------------------------------------------------------
// Time scale (script.c): slow motion, hit-stop and freezing parts of the scene in play sessions.
// The session's game time runs at Time_Scale(); a node's own time also runs at the scale of it and
// its ancestors (Time_SetNodeScale). on_update's dt, tasks, animation and particles of a node use its
// time; physics and the time of day use the session's. Everything resets to 1 at Script_Begin.
// Lua: time.scale(), time.set_scale(s), time.node_scale(node) (its own setting),
//      time.set_node_scale(node, s), time.hit_stop(seconds [, scale]), time.game(), time.now(),
//      time.dt() (this update's game dt), time.real_dt()
// ----------------------------------------------------------------------------
void Time_SetScale(float s);                 // clamped to 0..100
float Time_Scale(void);                      // the session scale times a running hit-stop's
// For real seconds the session runs at scale (0 freezes); a later hit-stop replaces a running one
void Time_HitStop(float seconds, float scale);
void Time_SetNodeScale(int id, float s);     // clamped to 0..100; 1 removes the setting
float Time_OwnNodeScale(int id);             // the node's own setting (1 if none)
float Time_NodeScale(int id);                // the product over the node and its ancestors (not the session's)
double Time_Game(void);                      // game seconds since Script_Begin (the scale applies)

// ----------------------------------------------------------------------------
// Debug drawing and the profiler (debug.c)
//
// Debug shapes are drawn over the 3D view by Play_RenderView (depth tested, unlit) for `seconds`
// (0: one frame), and text at a 3D point by DebugDraw_RenderText. They work in and out of play.
// Lua: draw.line(a, b [, color [, seconds]]), draw.ray(origin, dir [, ...]), draw.sphere(center, r [, ...]),
//      draw.box(center, size [, ...]), draw.point(p [, ...]), draw.text(p, text [, ...]),
//      draw.colliders(on) (wireframes of every collider; F4 toggles it while playing)
// The profiler times named zones each frame (CPU milliseconds, averaged) and shows them with the
// frame time, draw calls, scripts, tasks, bodies, particles and Lua memory: F3 while playing.
// Lua: profiler.show([on]) (no argument: toggle), profiler.begin(name), profiler.finish()
// ----------------------------------------------------------------------------
void DebugDraw_Line(Vector3 a, Vector3 b, Color c, float seconds);
void DebugDraw_Sphere(Vector3 center, float radius, Color c, float seconds);
void DebugDraw_Box(Vector3 center, Vector3 size, Color c, float seconds);
void DebugDraw_Text(Vector3 at, const char *text, Color c, float seconds);
void DebugDraw_Colliders(bool on);
bool DebugDraw_CollidersOn(void);
int DebugDraw_Count(void);                   // shapes and texts waiting to be drawn or still showing
void DebugDraw_Tick(float dt);               // ages the shapes: those that have been drawn and run out go
void DebugDraw_Clear(void);
void DebugDraw_Render(void);                 // inside Render_MainBegin / End (Play_RenderView calls it)
void DebugDraw_RenderText(Camera3D cam, Rectangle view);    // after the 3D view, in screen units

#define PROFILE_ZONES 32
typedef struct ProfileZone {
    char name[24];
    double ms;                  // milliseconds this frame (zones of the same name add up)
    double avg;                 // smoothed over about half a second
    int depth;                  // nesting depth when it was opened
} ProfileZone;
void Profile_Begin(const char *name);        // zones nest; a zone ends with Profile_End
void Profile_End(void);
void Profile_FrameEnd(void);                 // closes the frame: averages, then clears this frame's times
int Profile_Zones(const ProfileZone **out);  // the zones seen so far (they stay listed once seen)
double Profile_ZoneAvg(const char *name);    // smoothed milliseconds of a zone, 0 if never seen
void Profile_Show(bool on);
bool Profile_Shown(void);
void Profile_Draw(Rectangle view);           // the overlay (when shown), in screen units
void Profile_ScriptTime(int fileIndex, double ms);          // script.c: time spent in a script file's hooks
// The script files that took the most time (smoothed ms), up to max; names point into the engine
int Profile_TopScripts(const char **names, double *ms, int max);

// The ProceduralMesh component (COMP_PROC_MESH) and class (CLS_PROC_MESH): geometry made by the
// build(node, mesh) function of a Lua file, in the editor and in the game. The file's `params`
// table declares parameters; they are stored here, edited in the Inspector, saved like other
// properties and read in Lua as node.<name>. See docs/procedural.html.
typedef struct ProcMeshData {
    char path[OBJ_NAME];        // .lua file relative to the data folder, e.g. "scripts/rock.lua"
    bool castShadow;
    int paramCount;
    ProcParam params[PROC_MAX_PARAMS];   // in the order the file declares them
} ProcMeshData;
#define PROC_MESH_DATA(o) OBJ_COMP(o, COMP_PROC_MESH, ProcMeshData)
extern const char *const ProcMesh_Extensions[1];    // ".lua" (the editor offers a build template for these)

// ----------------------------------------------------------------------------
// World (world*.c): terrain, paths and roads, water, and the environment (time of day, clouds)
//
// Terrain: a height field centered on the node (only its position applies). Its heights come from
// a Lua file with a `height(node, x, z)` function (world coordinates; the result is added to the
// node's height), and its colors from the file's optional `ground_color(node, x, z, h, slope, path)`
// function (h: the height from height(), after paths flattened it; slope: 0 flat .. 1 vertical;
// path: the distance to the nearest flattening path). The file's `params` table adds
// properties, as in build scripts. When no game ground function is set, Scene_GroundHeight is
// the terrain's surface, so nodes that snap stand on it.
//
// Path: a smooth curve (Catmull-Rom) through the node's children, in the order of the scene tree.
// It can follow the terrain (smoothed, never below min_height), flatten the terrain around it and
// draw a road. Scripts ask where it goes with node:path_point(s), node:path_closest(pos) and
// scene.nearest_path(pos).
//
// Water: a flat transparent plane. WorldEnvironment: the start hour and length of a day, fog,
// light levels and clouds, read by the play session (play.c).
// The terrain and paths update in Scene_Sync when their values, their points or the file change.
// ----------------------------------------------------------------------------
typedef struct TerrainData {
    char path[OBJ_NAME];        // .lua file with height(node, x, z), e.g. "scripts/terrain.lua"; "" = flat
    float size;                 // full width in meters (square)
    int resolution;             // cells per side
    Color color;                // when the file has no color function: the grass color
    bool castShadow;
    int paramCount;
    ProcParam params[PROC_MAX_PARAMS];
} TerrainData;
#define TERRAIN_DATA(o) OBJ_COMP(o, COMP_TERRAIN, TerrainData)

typedef struct PathData {
    bool closed;                // a loop: the last point joins the first
    float spacing;              // meters between samples along the curve
    bool followTerrain;         // heights come from the terrain below (smoothed), not from the points
    float smoothing;            // meters averaged along the path when following the terrain
    float minHeight;            // the path never goes lower (world height), e.g. above water
    bool flatten;               // the terrain meets the path's height around it
    float falloff;              // meters beyond the road's shoulders over which the terrain blends back
    bool road;                  // draw a road along it
    float width;                // road width (asphalt) in meters
    float shoulder;             // gravel strip on each side, in meters
    Color asphalt, gravel, edgeLine, centerLine;
} PathData;
#define PATH_DATA(o) OBJ_COMP(o, COMP_PATH, PathData)

typedef struct WaterData {
    float size;                 // full width in meters (square, centered on the node)
    Color color;                // alpha = opacity
} WaterData;
#define WATER_DATA(o) OBJ_COMP(o, COMP_WATER, WaterData)

typedef struct EnvironmentData {
    float startHour;            // time of day when play starts, 0..24
    float dayMinutes;           // real minutes per game day
    bool timeFlows;
    float fogDensity;
    float sunIntensity, ambientIntensity;   // 1 = normal
    // Physical units: the sun, sky and moon at real light levels (lux), Light intensities in candela
    // with inverse-square falloff, and an automatic exposure (Play_SkyEnv). Off: the engine's own scale.
    bool physicalUnits;
    float exposureComp;         // EV added to the automatic exposure (+1: twice as bright)
    float minEv;                // the darkest scenes (night) are exposed no further than this EV100
    // Post effects (Render_SetPostFx)
    bool bloom;
    float bloomIntensity, bloomThreshold, bloomSpread;
    bool ssao;
    float ssaoRadius, ssaoIntensity, ssaoDistance;
    int ssaoSamples;
    int clouds;                 // number of cloud clusters
    int cloudSeed;
    float cloudHeight;          // meters above the node
    float cloudSpread;          // radius in meters
} EnvironmentData;
#define ENVIRONMENT_DATA(o) OBJ_COMP(o, COMP_ENVIRONMENT, EnvironmentData)

// ----------------------------------------------------------------------------
// Light probes (probes.c): baked indirect light (global illumination) for the lit shader
//
// A LightProbeVolume node (CLS_PROBE_VOLUME, component COMP_PROBE_VOLUME) is a box of probes around
// it, axis aligned (the node's rotation and scale do not apply). Baking renders the scene around
// each probe (the sun with shadows, lights, emissive parts and the sky) and keeps it as spherical
// harmonics (9 colors per probe); each bounce bakes again with the previous bounce's light on the
// surfaces. Surfaces inside a volume - static and moving alike - then take their ambient light from
// the probes instead of the sky's hemisphere, and their sky reflections dim with it. The result is
// saved to the volume's .probes file (in probes/), loaded by Play_RenderView. The light is baked for
// one time of day; Intensity scales it.
// ----------------------------------------------------------------------------
#define MAX_PROBE_VOLUMES 4         // volumes the shader uses at once (the nearest to the camera)
#define PROBE_AXIS_MAX    48        // probes along one axis of a volume
#define PROBE_MAX         16384     // probes in one volume
#define PROBE_CAPTURE     32        // pixels across each of the six views a probe renders
extern const char *const Probes_Extensions[1];  // ".probes"

typedef struct ProbeVolumeData {
    Vector3 size;               // the box's full extents, centered on the node (world axes)
    float spacing;              // meters between probes (each axis gets at least 2)
    int bounces;                // 1..4
    float intensity;            // multiplies the baked light (1 = as baked)
    float normalBias;           // fraction of the spacing a lookup moves out along the surface normal (less light leaking through walls)
    char data[OBJ_NAME];        // the baked .probes file (Probes_Bake fills it in)
} ProbeVolumeData;
#define PROBE_VOLUME_DATA(o) OBJ_COMP(o, COMP_PROBE_VOLUME, ProbeVolumeData)

typedef struct ProbeBakeStats {
    int volumes, probes;        // baked
    double seconds;
} ProbeBakeStats;

// The probe grid of a volume: dims probes per axis, origin the first probe, step between probes. False if it has too many.
bool Probes_Grid(Vector3 center, const ProbeVolumeData *d, int dims[3], Vector3 *origin, Vector3 *step);
// Bakes the visible volumes of the scene (only == -1), or the volume node only, in the light of env (the sun,
// sky, ambient and fog; the scene's Light nodes are added per probe). Writes each volume's file and sets its
// data path. Call outside BeginDrawing / EndDrawing. False and err on failure (nothing is written then).
bool Probes_Bake(const Env *env, int only, ProbeBakeStats *stats, char *err, int errSize);
// Loads changed volume files and gives the renderer the volumes nearest viewPos (Play_RenderView calls it)
void Probes_Prepare(const Env *env, Vector3 viewPos);
// The baked light at p for a surface facing n (normalized; Vector3Zero: the average over all directions),
// in the units of Env colors without pre-exposure; false outside every loaded volume. Lua: probes.sample(p [, n]).
bool Probes_Sample(Vector3 p, Vector3 n, Vector3 *out);
void Probes_FreeAll(void);                       // GPU textures and loaded data (Render_Shutdown calls it)
int Probes_LoadedCount(void);                    // volume files loaded

// ----------------------------------------------------------------------------
// Reflection probes (reflections.c): baked reflections for shiny surfaces
//
// A ReflectionProbe node (CLS_REFLECTION_PROBE, component COMP_REFLECTION_PROBE) captures the scene
// around its position in six directions (the sun with shadows, lights, the light probes' indirect
// light, emissive parts and the sky) and keeps it prefiltered for each roughness, from mirror (level 0)
// to fully rough (the last level). Surfaces inside its box, axis aligned around the node (rotation and
// scale do not apply), reflect it instead of the sky: it fades in over Blend Distance from the box's
// faces, smaller boxes win over the larger ones they sit in, and the sky's reflection fills in the
// rest. Box Projection bends the reflection onto the box's walls, so a room's reflections line up
// with the room wherever the surface is (the box should then match the room). The result is saved to
// the probe's .refl file (in reflections/), loaded by Play_RenderView; it is baked for one time of day
// and Intensity scales it. Reflections do not see other reflection probes (only the sky's).
// ----------------------------------------------------------------------------
#define MAX_REFLECTION_PROBES 8     // probes the shader blends at once (those nearest the camera)
#define REFL_LEVELS           6     // roughness levels: roughness level/(REFL_LEVELS - 1)
#define REFL_CAPTURE          128   // pixels across each of the six views a probe renders
extern const char *const Reflections_Extensions[1];   // ".refl"

typedef struct ReflectionProbeData {
    Vector3 size;               // the box the probe reflects into, centered on the node
    float blend;                // meters inside the box's faces over which it fades in
    bool boxProjection;         // reflect onto the box's walls (a room) instead of infinitely far away (open ground)
    float intensity;            // 1 = as baked
    char data[OBJ_NAME];        // the baked .refl file (Reflections_Bake fills it in)
} ReflectionProbeData;
#define REFLECTION_PROBE_DATA(o) OBJ_COMP(o, COMP_REFLECTION_PROBE, ReflectionProbeData)

typedef struct ReflectionBakeStats {
    int probes;                 // baked
    double seconds;
} ReflectionBakeStats;

// Bakes the visible reflection probes of the scene (only == -1), or the probe node only, in the light of
// env (as Probes_Bake; the light probes' baked light is used too). Writes each probe's file and sets its
// data path. Call outside BeginDrawing / EndDrawing. False and err on failure (nothing is written then).
bool Reflections_Bake(const Env *env, int only, ReflectionBakeStats *stats, char *err, int errSize);
// Loads changed probe files and gives the renderer the probes nearest viewPos (Play_RenderView calls it)
void Reflections_Prepare(const Env *env, Vector3 viewPos);
// The baked reflection a surface at p sees in direction dir (normalized) at roughness 0..1, blended
// as the shader does (without the sky: false where no probe covers p), in the units of Env colors
// without pre-exposure. Lua: reflections.sample(p, dir [, roughness]).
bool Reflections_Sample(Vector3 p, Vector3 dir, float roughness, Vector3 *out);
void Reflections_FreeAll(void);                  // the atlas texture and loaded files (Render_Shutdown calls it)
int Reflections_LoadedCount(void);               // probe files loaded

// ----------------------------------------------------------------------------
// Navigation (nav.c): baked walkable areas and paths across them, for characters the game steers
//
// A NavVolume node (CLS_NAV_VOLUME, component COMP_NAV_VOLUME) is a box, axis aligned (the node's
// rotation and scale do not apply). Baking samples it in columns Cell Size apart against what physics
// treats as solid and still: the ground (or the visible terrains) and the colliders of nodes with no
// dynamic or kinematic RigidBody and no CharacterController above them; triggers do not count. A
// column keeps up to NAV_LAYERS walkable surfaces (floors over floors, bridges): flat enough (Max
// Slope) with room overhead for the agent (Agent Height). Neighbors within Step Height of each other
// connect; then the area shrinks by Agent Radius away from walls and drops, so a path keeps the
// agent's body clear of them. The result is saved to the volume's .nav file (in nav/). Paths stay
// within one volume: a point is in the first visible baked volume whose box holds it.
// Areas can be blocked while playing (doors, barricades); Script_Begin and Script_End clear them.
// ----------------------------------------------------------------------------
#define NAV_LAYERS       4          // walkable surfaces one column keeps
#define NAV_MAX_COLUMNS  (1 << 21)  // columns in one volume (size.x/cell * size.z/cell)
extern const char *const Nav_Extensions[1];     // ".nav"

typedef struct NavVolumeData {
    Vector3 size;               // the box's full extents, centered on the node (world axes)
    float cell;                 // meters between columns
    float agentRadius, agentHeight;
    float maxSlope;             // degrees
    float stepHeight;           // the highest step between neighboring cells an agent walks up or down
    char data[OBJ_NAME];        // the baked .nav file (Nav_Bake fills it in)
} NavVolumeData;
#define NAV_VOLUME_DATA(o) OBJ_COMP(o, COMP_NAV_VOLUME, NavVolumeData)

typedef struct NavBakeStats {
    int volumes, cells;         // baked; walkable cells (all layers)
    int regions;                // areas not connected to each other
    double seconds;
} NavBakeStats;

// Bakes the visible volumes of the scene (only == -1), or the volume node only, writes each volume's
// file and sets its data path. False and err on failure (nothing is written then).
bool Nav_Bake(int only, NavBakeStats *stats, char *err, int errSize);
// A path from one point to another over the walkable area: the points to walk through, from the walkable
// point nearest from to the one nearest to (each within about two cells and an agent height). Returns how
// many points it wrote (up to max; at least 2), 0 if there is no path. Corners are cut where the way is clear.
int Nav_FindPath(Vector3 from, Vector3 to, Vector3 *out, int max);
// The walkable point nearest p within maxDist (3D); false if none
bool Nav_Nearest(Vector3 p, float maxDist, Vector3 *out);
// Can an agent walk straight from a to b (over steps and slopes, not off ledges or into walls)? *stop
// (may be NULL) gets how far it gets: b when clear.
bool Nav_LineClear(Vector3 a, Vector3 b, Vector3 *stop);
// A random walkable point within radius of center that can be reached from it (when center is walkable); false if none
bool Nav_RandomPoint(Vector3 center, float radius, Vector3 *out);
// Blocks (or opens again) the walkable cells whose centers are in the box, in every loaded volume; returns how many changed
int Nav_SetBlocked(BoundingBox box, bool blocked);
void Nav_ClearBlocked(void);                     // opens every blocked cell (Script_Begin, Script_End)
bool Nav_Covers(Vector3 p);                      // p is inside a visible, baked volume
// The baked area of the volume node as line segments in world space (the outline of its walkable cells,
// blocked cells crossed out): pairs of points in out, up to max points. Returns the number of points.
int Nav_DebugLines(int id, Vector3 *out, int max);
void Nav_FreeAll(void);                          // drops every loaded .nav file

// ----------------------------------------------------------------------------
// Sequences (sequence.c): timelines for cutscenes and scripted moments, saved as .seq text files and
// edited in the editor's Timeline. A sequence has tracks; each track drives one actor, named by a
// role. A play binds roles to nodes (seq.play(path, { hero = node })); a role left unbound means
// the scene's node with that name. Transform and Property tracks blend between keys; the other
// tracks act when the playhead crosses a key. Skipping jumps to the end: actors take their final
// pose, events still fire (marked skipped), sounds do not play.
// ----------------------------------------------------------------------------
#define SEQ_MAX_TRACKS  64
#define SEQ_MAX_PLAYING 32
extern const char *const Seq_Extensions[1];      // ".seq"
typedef enum {
    SEQ_TRANSFORM,      // keys: position, rotation (degrees), scale of the actor (local, or relative to where it starts)
    SEQ_ANIMATION,      // keys: play clip text on the actor's Animator, fading over duration, looping if flag
    SEQ_CAMERA,         // keys: show Camera node (role) text, blending over duration with ease
    SEQ_SOUND,          // keys: play sound file text at volume on bus arg; at the actor's position within range (duration) if the track has an actor
    SEQ_EVENT,          // keys: event text with argument arg: on_event in Lua, on_sequence_event(name, arg) on the actor's script
    SEQ_VISIBLE,        // keys: show (flag) or hide the actor
    SEQ_PROPERTY,       // keys: a number, vec3 or color property of the actor (track prop), blended
    SEQ_TRACK_TYPES
} SeqTrackType;
typedef enum { SEQ_EASE_LINEAR, SEQ_EASE_IN, SEQ_EASE_OUT, SEQ_EASE_IN_OUT, SEQ_EASE_STEP, SEQ_EASES } SeqEase;
extern const char *const Seq_TrackNames[SEQ_TRACK_TYPES];   // "transform", "animation", ... (the file's names)
extern const char *const Seq_TrackLabels[SEQ_TRACK_TYPES];  // "Transform", "Animation", ...
extern const char *const Seq_EaseNames[SEQ_EASES];          // "linear", "in", "out", "in_out", "step"

typedef struct SeqKey {
    float time;                 // seconds from the start
    int ease;                   // SeqEase: how the value goes on to the next key; camera: the blend's curve
    Vector3 pos, rot, scale;    // transform
    float value[4];             // property: a number (value[0]), a vec3, or a color (0..255)
    float duration;             // animation: fade; camera: blend; sound: range (0: not spatial)
    float volume;               // sound
    bool flag;                  // animation: loop; visible: shown
    char text[OBJ_NAME];        // animation: clip; camera: camera role; sound: file; event: name
    char arg[OBJ_NAME];         // event: argument; sound: audio bus ("": master)
} SeqKey;

typedef struct SeqTrack {
    int type;                   // SeqTrackType
    char role[OBJ_NAME];        // the actor ("" for camera tracks and tracks with no actor)
    char prop[OBJ_NAME];        // property tracks: the property's key (as node[key] in Lua)
    bool relative;              // transform: keys are relative to the actor's transform when the play starts
    bool smooth;                // transform: positions follow a smooth curve through the keys
    bool muted;                 // skipped when playing
    int keyCount, keyCap;
    SeqKey *keys;               // sorted by time
} SeqTrack;

typedef struct Sequence {
    float length;               // seconds
    int trackCount;
    SeqTrack tracks[SEQ_MAX_TRACKS];
} Sequence;

typedef struct SeqBase { Vector3 pos, rot, scale; } SeqBase;   // an actor's local transform (relative tracks)

Sequence *Seq_New(void);                         // empty, 5 seconds long
void Seq_Free(Sequence *s);
Sequence *Seq_Clone(const Sequence *s);
Sequence *Seq_Parse(const char *text, char *err, int errSize);  // NULL on error (err says where)
char *Seq_ToText(const Sequence *s);             // the file's text; MemFree it
Sequence *Seq_Load(const char *rel, char *err, int errSize);    // a .seq file relative to the data folder
bool Seq_Save(const Sequence *s, const char *rel);
int Seq_AddTrack(Sequence *s, int type, const char *role);      // its index, -1 if full
void Seq_RemoveTrack(Sequence *s, int t);
void Seq_MoveTrack(Sequence *s, int t, int to);
SeqKey Seq_DefaultKey(int type, float time);
int Seq_AddKey(SeqTrack *t, const SeqKey *k);    // kept in time order; a key at the same time is replaced; its index
void Seq_RemoveKey(SeqTrack *t, int k);
int Seq_ResortKey(SeqTrack *t, int k);           // after changing key k's time: its new index
int Seq_KeyBefore(const SeqTrack *t, float time);   // the last key at or before time, -1 if none
float Seq_LastKeyTime(const Sequence *s);
float Seq_Ease(int ease, float x);               // x 0..1
// The blended value of a transform / property track at time; false before its first key (nothing to apply)
bool Seq_SampleTransform(const SeqTrack *t, float time, Vector3 *pos, Vector3 *rot, Vector3 *scale);
bool Seq_SampleValue(const SeqTrack *t, float time, float v[4]);
int Seq_FindNode(const char *name);              // the scene's first node with that name, -1 if none
SeqBase Seq_BaseOf(int id);
// Sets what a transform, property or visible track says at time on actor (the editor's preview and
// skipping); base: the actor's start transform for relative tracks. Other track types do nothing.
void Seq_ApplyTrack(const SeqTrack *t, int actor, const SeqBase *base, float time);

// Playing, in a play session. A handle stays valid (and false for Seq_Playing) after the play ends.
typedef struct SeqPlayOptions {
    float speed;                // 1: as authored
    bool realTime;              // ignore the time scale and hit-stop
    bool restoreCamera;         // at the end, show the camera that showed before (if the sequence switched cameras)
    float blendOut;             // seconds for that
    int skipAction;             // an input action (Input_ActionIndex) that skips it; -1: none
} SeqPlayOptions;
SeqPlayOptions Seq_DefaultOptions(void);
// Plays a .seq file with roles bound to nodes (roles[i] -> nodes[i]); -1 (err says why) if it cannot.
int Seq_Play(const char *rel, const char *const *roles, const int *nodes, int bindCount, const SeqPlayOptions *opt, char *err, int errSize);
int Seq_PlayData(const Sequence *s, const char *const *roles, const int *nodes, int bindCount, const SeqPlayOptions *opt);   // copies s
bool Seq_Playing(int h);
float Seq_Time(int h);
float Seq_Length(int h);
int Seq_Actor(int h, const char *role);          // the node the role is bound to in that play, -1 if none
void Seq_Skip(int h);                            // to the end at once
void Seq_Stop(int h);                            // ends it where it is (no final pose, no finish event)
void Seq_Seek(int h, float time);                // forward: as skipping that far; back: the pose there, nothing fires
void Seq_SetPaused(int h, bool paused);
void Seq_SetSpeed(int h, float speed);
int Seq_PlayingCount(void);
void Seq_SkipAll(void);
// Called for each event key crossed, and when a play finishes (name NULL); skipped: by Seq_Skip / Seq_Seek
void Seq_SetListener(void (*fn)(int h, const char *name, const char *arg, bool skipped));
void Seq_Update(float dt, float realDt);         // Script_Update calls it after the tasks
void Seq_StopAll(void);                          // the session ends

float Noise_Value(float x, float z);             // smooth value noise, -1..1, features about 1 unit apart
float Noise_Fbm(float x, float z, int octaves);  // Noise_Value summed over octaves (frequency x2.03, amplitude x0.5), about -1..1
Vector3 Scene_GroundNormal(float x, float z);    // from Scene_GroundHeight around (x, z)
bool Terrain_HeightAt(float x, float z, float *h);   // the surface of the terrain under (x, z); false if none
float Path_Length(int id);                       // meters along a Path node's curve; 0 if not a path (or no points)
// The point s meters along the path (wrapped on a loop, clamped otherwise) and the horizontal direction there
bool Path_PointAt(int id, float s, Vector3 *pos, Vector3 *tangent);
// Horizontal distance from p to the path, the closest point on it and how far along it lies; -1 if not a path
float Path_Closest(int id, Vector3 p, Vector3 *point, float *s);
int Path_Nearest(Vector3 p, float *dist);        // the visible Path node closest to p, or -1
const EnvironmentData *Scene_Environment(void);  // the first visible WorldEnvironment's data, or NULL
// Clouds of the environment and Water nodes, after the opaque scene (inside Render_MainBegin/End)
void Scene_DrawTransparent(const Env *env);
// Parts with alpha blend materials, after the opaque scene (inside Render_MainBegin/End): objects
// sorted back to front, depth not written, no shadows
void Scene_DrawBlended(Vector3 camPos);

// For ScriptFn functions: Lua values the engine uses
void Script_PushVec3(struct lua_State *L, Vector3 v);
Vector3 Script_ToVec3(struct lua_State *L, int idx);     // a vec3 or a table with x, y, z; raises a Lua error otherwise
void Script_PushNode(struct lua_State *L, int id);       // nil if id is not a live node
int Script_ToNode(struct lua_State *L, int idx);         // the node's id; raises a Lua error if it is not a live node

// ----------------------------------------------------------------------------
// Saved games (save.c): Lua values kept as text files in the project's "saves" folder. The text
// looks like a Lua table constructor but is read by a parser that runs no code. Saved: booleans,
// numbers (integers stay integers), strings, tables (string, number or boolean keys; nil values
// are left out), vec3 and color. Other metatables are dropped (the fields are kept); functions
// and nodes cannot be saved.
//
// Lua functions, in the table "save" (every play session):
//   save.write(name, value)        true, or false and a message; raises an error for a value that
//                                  cannot be saved. name: 1-64 letters, digits, _ or -
//   save.read(name)                the value, or nil and a message (no such save, or a damaged file)
//   save.exists(name), save.delete(name), save.list()  (names, sorted)
//   save.encode(value), save.decode(text)   the same text without a file
// ----------------------------------------------------------------------------
#define SAVE_NAME_MAX 64
const char *Save_Dir(void);                      // <data folder>/saves
bool Save_ValidName(const char *name);
// Text for the Lua value at idx, malloc'd (free it); NULL with a message in err if it cannot be saved
char *Save_Encode(struct lua_State *L, int idx, char *err, int errSize);
// Pushes the value text holds; false (nothing pushed) with a message in err if the text is not valid
bool Save_Decode(struct lua_State *L, const char *text, char *err, int errSize);
bool Save_WriteText(const char *name, const char *text);   // replaces the file safely (a new file, then a rename)
char *Save_ReadText(const char *name);           // malloc'd (free it), NULL if there is no such save
bool Save_Exists(const char *name);
bool Save_Delete(const char *name);
int Save_List(char out[][SAVE_NAME_MAX + 1], int max);   // save names, sorted; returns the count

// ----------------------------------------------------------------------------
// UI layouts (ui_layout.c, ui_draw.c, script_api_ui.c): menus and HUDs drawn with raygui
//
// A layout (.ui file, made in the editor) is a tree of widgets: containers (Box, Panel, Group),
// raygui controls (Label, Button, Toggle, CheckBox, Slider, ProgressBar, ComboBox, Dropdown,
// Spinner, TextBox...) and HUD pieces (Rect, Meter, Image). The layout is designed at a reference
// size (e.g. 1280 x 720) and scaled to the screen; each widget is placed in its parent by an anchor
// per axis (start, center, end or stretch) plus offsets, so it keeps to its edge on any aspect ratio.
// A container can stack its children vertically or horizontally instead (menus).
//
// Values: widgets show and change named values (UiVar_*): a widget's `bind` names the value a
// slider, checkbox, meter... shows and changes, and text may contain {name} or {name:%.1f}
// (printf format for numbers). visible_if / enabled_if name a value that must be true ("!name": false).
// Names starting with $ are the engine's: $fps, $time (seconds since play started), $volume
// (master volume 0..1, writable), $fullscreen (writable), $scene; Play adds $hour and $clock.
//
// Actions: what a button does when clicked, or a value widget when changed:
//   close                 close this layout            open:<file.ui>     open another on top
//   swap:<file.ui>        close this, open the other   toggle:<file.ui>   open or close a layout
//   scene:<file.scene>    game.load_scene               reload            game.reload_scene
//   quit                  end the game (UiRun_QuitRequested; the editor stops playing)
//   call:<function>       fn(widget, value, layout) of the layout's script, else a global function
//   event:<name>          every node script's on_ui(self, name, widget, layout)
// Several actions run in order when separated by ';' ("call:save_settings; close").
//
// Layout options: pause (the game stops while it is open), modal (layouts below and the node
// scripts get no input), cursor (shows the mouse), backdrop (a color over the screen behind),
// back (the action for Esc / gamepad B), layer (draw order: higher on top), script (a Lua file
// with on_open(layout), on_close(layout), on_update(layout, dt) and the call: functions).
// Modal layouts can be used with the keyboard and gamepad: up/down (W/S, d-pad, left stick) move the
// focus, left/right change sliders and lists, Enter / Space / pad A press, Esc / pad B is `back`.
//
// Lua functions, in the table "ui" (every play session):
//   ui.open(file [, layer])  ui.close(file)  ui.toggle(file)  ui.is_open(file)  ui.close_all()
//   ui.set(name, value)  ui.get(name)       (also ui.vars.name = value / ui.vars.name)
//   ui.show(file, widget, on)  ui.enable(file, widget, on)  ui.set_text(file, widget, text)
//   ui.focus(file, widget)  ui.top()        (the topmost open layout's file, nil if none)
// The UICanvas component opens its layout when play starts (Open On Start).
// ----------------------------------------------------------------------------
#define UI_MAX_WIDGETS  128
#define UI_NAME         32     // widget and value names, terminator included
#define UI_TEXT         128
#define UI_ACTION       96
#define UI_MAX_OPEN     16     // layouts open at once
#define UI_MAX_VARS     256
extern const char *const Ui_Extensions[1];          // ".ui"

typedef enum {
    UI_BOX, UI_PANEL, UI_GROUP,                                     // containers
    UI_LABEL, UI_BUTTON, UI_LABEL_BUTTON, UI_TOGGLE, UI_TOGGLE_GROUP, UI_CHECKBOX,
    UI_SLIDER, UI_PROGRESS, UI_COMBO, UI_DROPDOWN, UI_SPINNER, UI_TEXTBOX, UI_LINE, UI_STATUS,
    UI_RECT, UI_METER, UI_IMAGE,                                    // HUD pieces (no raygui control)
    UI_TYPE_COUNT
} UiType;
typedef enum { UI_ANCHOR_START, UI_ANCHOR_CENTER, UI_ANCHOR_END, UI_ANCHOR_STRETCH } UiAnchor;  // left/top, center, right/bottom, stretch
typedef enum { UI_STACK_NONE, UI_STACK_VERTICAL, UI_STACK_HORIZONTAL } UiStack;
typedef enum { UI_SCALE_FIT, UI_SCALE_NONE, UI_SCALE_WIDTH, UI_SCALE_HEIGHT } UiScaleMode;
typedef enum { UI_THEME_DARK, UI_THEME_LIGHT, UI_THEME_AMBER, UI_THEME_OCEAN, UI_THEME_COUNT } UiTheme;

typedef struct UiWidget {
    char name[UI_NAME];         // unique in the layout
    int type;                   // UiType
    int parent;                 // widget index, -1: the screen. Children always come after their parent.
    int anchorX, anchorY;       // UiAnchor
    // In reference units. start: offset from the left/top edge; center: offset of the center;
    // end: offset from the right/bottom edge; stretch: x/y = left/top margin, w/h = right/bottom margin
    float x, y, w, h;
    char text[UI_TEXT];         // {value} substitutions; lists (combo, toggle group...) are "A;B;C"
    char bind[UI_NAME];         // the value it shows / changes; "" = none
    char action[UI_ACTION];     // see "Actions"
    char visibleIf[UI_NAME], enabledIf[UI_NAME];
    float value;                // starting value when the bound value is not set yet (and the editor's preview)
    float min, max, step;       // slider, progress, meter, spinner; step: keyboard/gamepad change
    int textSize;               // 0: the layout's
    int align;                  // text: 0 left, 1 center, 2 right
    Color color, color2;        // Rect fill/border, Meter fill/back, Label/Image tint; alpha 0 = theme's
    float radius;               // Rect / Meter corner radius (reference units)
    bool hidden, disabled;      // starts hidden (ui.show shows it) / starts disabled
    int stack;                  // containers: UiStack
    float spacing, padding;     // containers: gap between stacked children, inner margin
    char image[OBJ_NAME];       // Image: a .png file relative to the data folder
} UiWidget;

typedef struct UiLayout {
    int width, height;          // reference size
    int scaleMode;              // UiScaleMode
    int theme;                  // UiTheme
    int textSize;               // default text size (reference units)
    Color accent;               // overrides the theme's focus/pressed color (alpha 0: theme's)
    Color backdrop;             // drawn over the whole screen under the layout (alpha 0: none)
    int layer;
    bool pause, modal, cursor;
    char back[UI_ACTION];       // action for Esc / gamepad B ("" = none)
    char script[OBJ_NAME];      // .lua file ("" = none)
    char font[OBJ_NAME];        // .ttf / .otf file ("" = raylib's default font)
    int widgetCount;
    UiWidget widgets[UI_MAX_WIDGETS];
} UiLayout;

// Widget types
const char *UiType_Name(int type);               // "Button"...
int UiType_ByName(const char *name);             // -1 if unknown
bool UiType_IsContainer(int type);
bool UiType_HasValue(int type);                  // shows / changes a number or a flag (bind)
bool UiType_Focusable(int type);                 // can take the keyboard/gamepad focus
// Layouts (data)
void UiLayout_Init(UiLayout *l);                 // empty, with the defaults (1280 x 720, fit, dark)
void UiWidget_Init(UiWidget *w, int type);       // defaults for the type: size, text, range
bool UiLayout_Load(UiLayout *l, const char *path, char *err, int errSize);   // path relative to the data folder
bool UiLayout_Save(const UiLayout *l, const char *path);
char *UiLayout_ToText(const UiLayout *l);        // the file's text, malloc'd (free it)
bool UiLayout_FromText(UiLayout *l, const char *text, char *err, int errSize);   // unknown keys are skipped with a warning in err; false (an empty layout) for a newer format
int UiLayout_Find(const UiLayout *l, const char *name);         // -1 if none
int UiLayout_Add(UiLayout *l, int type, int parent);            // last child of parent (-1: the screen); returns the index, -1 if full
void UiLayout_Remove(UiLayout *l, int i);                       // with its children
int UiLayout_Duplicate(UiLayout *l, int i);                     // with its children, placed after it; returns the copy's index
int UiLayout_Move(UiLayout *l, int i, int dir);                 // swap with the previous (-1) / next (+1) sibling; returns the new index
int UiLayout_SetParent(UiLayout *l, int i, int parent);         // as the last child (keeps it on screen); returns the new index, -1 if not allowed
int UiLayout_ChildCount(const UiLayout *l, int i);              // descendants of i (they follow it in the array)
void UiLayout_UniqueName(UiLayout *l, int i);                   // renames i if another widget has its name
bool UiLayout_IsAncestor(const UiLayout *l, int ancestor, int i);
// Placement
float UiLayout_Scale(const UiLayout *l, float viewW, float viewH);
// Every widget's rectangle on screen for view; shown[i] (may be NULL) says whether it is visible
// (hidden widgets and their children take no room). values: evaluate visible_if (else ignored).
void UiLayout_Rects(const UiLayout *l, Rectangle view, bool values, Rectangle *out, bool *shown);
// Moves / resizes widget i so it lands on r (screen units for view), keeping its anchors.
// Stacked children only take the size.
void UiLayout_SetRect(UiLayout *l, int i, Rectangle view, Rectangle r);
// Drawing (with raygui). A UiDrawState holds what one open layout remembers between frames.
typedef struct UiDrawState {
    int focus;                  // widget with the keyboard/gamepad focus, -1: none
    bool navUsed;               // the focus was moved with keys (drawn until the mouse moves)
    int openDropdown, editing;  // widget whose dropdown is open / text box is being edited, -1: none
    char editBuf[UI_TEXT];
    Vector2 lastMouse, lastStick;
} UiDrawState;
typedef struct UiEvent { int widget; bool changed; } UiEvent;    // changed: a value changed (else a click)
#define UI_DRAW_LOCKED  1      // no input (the editor, layouts under a modal one)
#define UI_DRAW_NAV     2      // keyboard / gamepad navigation and the back key
#define UI_DRAW_EDITOR  4      // missing values show as {name}; visible_if is ignored
void UiDrawState_Init(UiDrawState *st);
// Draws the layout into view and returns how many events (clicks, changes) it put in ev
int UiLayout_Draw(const UiLayout *l, Rectangle view, UiDrawState *st, int flags, UiEvent *ev, int maxEv, bool *back);
void Ui_FormatText(const char *text, char *out, int size, bool editor);   // {value} substitution
void Ui_ClearCache(void);                        // frees the fonts and images layouts loaded

// Values
void UiVar_SetNum(const char *name, double v);
void UiVar_SetBool(const char *name, bool v);
void UiVar_SetText(const char *name, const char *text);
bool UiVar_GetNum(const char *name, double *out);   // false if not set (a text value converts if it is a number)
bool UiVar_Has(const char *name);
bool UiVar_True(const char *name);               // set, and not 0 / false / "" ("!name" inverts)
void UiVar_Text(const char *name, const char *fmt, char *out, int size);   // as text (fmt: printf format for a number, NULL: %g)
void UiVar_Remove(const char *name);
void UiVar_Clear(void);                          // also when a play session begins

// The open layouts of the play session (script_api_ui.c). Script_Begin opens the layouts of
// UICanvas nodes; Script_Update runs layout scripts; the host draws with UiRun_Draw.
bool UiRun_Open(const char *path, int layer);    // layer < -999: the file's; false if it cannot be read
void UiRun_Close(const char *path);
void UiRun_CloseAll(void);
bool UiRun_IsOpen(const char *path);
void UiRun_Toggle(const char *path);
int UiRun_OpenCount(void);
UiLayout *UiRun_Layout(const char *path);        // the open copy (scripts may change it), NULL if not open
void UiRun_Draw(Rectangle view);                 // every open layout, then runs the actions they raised
bool UiRun_Paused(void);                         // an open layout pauses the game
bool UiRun_CapturesInput(void);                  // an open layout is modal
bool UiRun_WantsCursor(void);                    // an open layout shows the mouse
bool UiRun_QuitRequested(void);                  // a "quit" action ran (cleared by Script_Begin)
void UiRun_RunAction(const char *path, const char *widget, const char *action, double value);   // as if a widget of the open layout path raised it

typedef struct UiCanvasData {
    char path[OBJ_NAME];        // .ui file relative to the data folder
    bool openOnStart;
} UiCanvasData;
#define UI_CANVAS_DATA(o) OBJ_COMP(o, COMP_UI_CANVAS, UiCanvasData)

// ----------------------------------------------------------------------------
// Camera rigs (camera.c): the Camera class (component CameraRig), blending, shake and lock-on
//
// A Camera node is a viewpoint the game switches to. Modes:
//   Fixed: at the node, looking along its +Z axis (or at its target, like a security camera).
//   Follow: behind its target: offset is in the target's frame (x right, y up, z forward, so
//           0 2.5 -5 is above and behind), looking at the target lifted by look_height.
//   Orbit: around its target (or itself) at distance, turned by the mouse like the play camera.
// lag smooths its motion (seconds; 0 is rigid); collide pulls it in front of walls between it and
// what it looks at. Switching cameras blends over the given seconds (eased); with no Camera
// active the host's own camera (the play session's orbit camera) shows. Shakes add up and fade.
// Lock-on (Camera_LockOn): follow and orbit cameras (and the play camera) turn to keep the locked
// node in view beyond their target, and look between the two.
// Play_Update runs Camera_Update after its own camera; the session runs Camera_Begin / Camera_End
// (Script_Begin / Script_End): a Camera with start_active set becomes active when play starts.
//
// Lua functions, in the table "camera" (play sessions):
//   camera.activate(node [, blend [, ease]])    switch to a Camera node (nil: back to the play
//                                  camera), blending over blend seconds (default 0); ease names a
//                                  curve: linear, in_quad, out_quad, in_out_quad (default), in_cubic,
//                                  out_cubic, in_out_cubic, smooth
//   camera.active()                the active Camera node, nil for the play camera
//   camera.blending()              a blend is in progress
//   camera.shake(strength [, duration [, frequency]])   degrees of wobble fading over duration
//                                  (default 0.4 s) at frequency (default 15 Hz)
//   camera.lock_on(node), camera.lock_target()          nil unlocks
//   camera.set_target(cam, node)   the node a Camera follows or looks at (overrides its target name)
//   camera.position(), camera.look_point(), camera.forward(), camera.fov()   what is shown now
//   camera.yaw()                   radians, 0 looks along +Z (the same as game.camera_yaw)
// ----------------------------------------------------------------------------
typedef enum { CAMRIG_FIXED, CAMRIG_FOLLOW, CAMRIG_ORBIT, CAMRIG_MODE_COUNT } CameraRigMode;
typedef struct CameraRigData {
    int mode;                   // CameraRigMode
    char target[OBJ_NAME];      // name of the node it follows or looks at ("" = none)
    Vector3 offset;             // follow: from the target, in its frame
    float distance;             // orbit
    float lookHeight;           // looks at the target's origin raised this much
    float fov;                  // vertical, degrees
    float lag;                  // seconds of smoothing (0: rigid)
    bool collide;               // kept in front of walls
    bool startActive;           // active when play starts
} CameraRigData;
#define CAMERA_RIG_DATA(o) OBJ_COMP(o, COMP_CAMERA_RIG, CameraRigData)

void Camera_Begin(void);                         // a session starts: no shakes, no lock, start_active Camera
void Camera_End(void);
// The host's camera in, the camera to show out. dt: real seconds (blends, lag and orbit use game
// time, shakes real time); look: the mouse's turn this frame (pixels), for orbit cameras.
void Camera_Update(float dt, Vector2 look, Camera3D *cam);
// Switch to Camera node id (-1: the host's camera) over blend seconds with ease (NULL: in-out quad)
bool Camera_Activate(int id, float blend, float (*ease)(float));
int Camera_Active(void);                         // -1: the host's camera
bool Camera_Blending(void);
void Camera_Shake(float strength, float duration, float frequency);
void Camera_LockOn(int id);                      // -1 unlocks
int Camera_LockTarget(void);
void Camera_SetTarget(int cam, int target);      // -1: back to the target name
Camera3D Camera_Current(void);                   // what the last Camera_Update returned
// For a host's own orbit camera: turns yaw and pitch (radians) to keep the locked node in view
// past focus; false (and nothing changes) without a lock.
bool Camera_LockOnAngles(Vector3 focus, float *yaw, float *pitch, float dt);

// ----------------------------------------------------------------------------
// Play (play.c): a ready-made way to run a scene - a daylight sky, an orbit camera, the scene's
// scripts and a small HUD. Used by the default game module and player.exe; a game may use it,
// or write its own session with the Render_* and Script_* functions.
//
// Lua functions it adds, in the table "game" (Play_Init):
//   game.follow(node[, distance])  the camera orbits node (nil: free camera, WASD moves it)
//   game.set_follow_offset(v)      where the orbit centre sits from 1.5 m above the followed node, in
//                                  the camera's frame: v.x to its right, v.y up, v.z ahead (over the
//                                  shoulder for aiming); it eases there. game.follow_offset() reads it
//   game.player_position()         the followed node's position, else the camera's target
//   game.camera_yaw(), game.set_camera_yaw(r)       radians; 0 looks along +Z
//   game.camera_pitch(), game.set_camera_pitch(r)   radians above the horizon
//   game.camera_idle()             seconds since the mouse last turned the camera
//   game.set_fov(degrees)          vertical field of view the camera eases to (default 60)
//   game.hour(), game.set_hour(h)  time of day, 0..24
//   game.load_scene(path)          switch to a scene file (relative to the project folder) at the end of
//                                  this update: on_stop runs, the file replaces the scene, the new scene's
//                                  scripts start. True, or false and a message if there is no such file.
//   game.reload_scene()            load the current scene's file again (restart a level)
//   game.scene()                   the current scene's file, "" if it has none
//   game.state                     a table that survives game.load_scene (saved and read back with the
//                                  rules of save.encode); a new, empty table when play starts
// Scripts draw on the HUD in on_hud(self, width, height) (Script_DrawHud).
// UI layouts: the project's hud opens each time a scene starts, its start_menu once at Play_Begin and
// its pause_menu with the "pause" input action. While a layout shows the mouse, the camera does not
// turn; while one is modal, keys do not reach the camera or scripts; while one pauses, time stops.
// The built-in help panel shows only while no layout is open. Play sets the UI values $hour and $clock.
// ----------------------------------------------------------------------------
typedef struct PlaySession {
    int follow;                 // node the camera orbits; -1: free camera
    float camYaw, camPitch, camDist;
    float camIdle;              // seconds since the mouse moved the camera
    float fovTarget;
    Vector3 followOffset;       // game.set_follow_offset: x right, y up, z ahead of 1.5 m above the followed node
    Vector3 camTarget;
    Camera3D cam;
    float timeOfDay;            // hours, 0..24
    float dayMinutes;           // real minutes per game day
    bool timePaused;
    bool cursorLocked;
    bool uiCursorShown;         // a UI layout showed the mouse last update
    char nextScene[OBJ_NAME];   // game.load_scene's file, loaded at the end of the update ("" = none)
    int sceneLoads;             // scenes loaded by game.load_scene since Play_Begin
} PlaySession;

Env Play_SkyEnv(float hour);                         // sun, sky, ambient and fog for the hour
// Cascaded shadow pass + sky + the lit scene into the given screen rectangle. The Light nodes
// nearest lightCenter (within 160 units) light it, the scene's baked light probes (Probes_Prepare) and
// reflection probes (Reflections_Prepare) too.
void Play_RenderView(Camera3D cam, Rectangle view, Env *env, Vector3 lightCenter);
void Play_Init(void);                                // adds the "game" Lua functions (once)
void Play_DefaultScene(void);                        // replaces the scene with a small sample world
// Replaces the scene with what a generator script builds (Script_RunGenerator), e.g. "scripts/world.lua";
// if the file is missing or fails, with Play_DefaultScene. True if the script built it.
bool Play_GenerateScene(const char *script);
void Play_Begin(PlaySession *s);                     // also starts the node scripts
void Play_Update(PlaySession *s, float dt, bool input);   // camera, time of day, scripts, Scene_Sync
void Play_Render(PlaySession *s, Rectangle view);    // the scene and the HUD
void Play_End(PlaySession *s);                       // stops the node scripts

// ----------------------------------------------------------------------------
// Game module: what a game provides so the editor can host it
// ----------------------------------------------------------------------------
typedef struct GameModule {
    const char *name;                   // shown in window titles; NULL: the project's name
    const char *exeName;                // standalone executable, launched by "Play in new window"
    const char *sceneFile;              // scene the editor opens and saves, relative to the data folder; NULL: the project's main scene
    const char *focusClass;             // class or component name the editor camera starts on (NULL: scene root)
    void (*init)(void);                 // register classes and load world data (window already open)
    void (*shutdown)(void);
    void (*generateDefaultScene)(void);
    float (*defaultPreviewHour)(void);  // NULL if the game has no time of day
    void (*renderEditorView)(Camera3D cam, Rectangle view, float previewHour);
    // Play session inside the editor viewport
    void (*playBegin)(void);
    void (*playUpdate)(float dt, bool input);
    void (*playRender)(Rectangle view);
    bool (*playCursorLocked)(void);
    void (*playSetCursorLocked)(bool locked);
    void (*playEnd)(void);              // play stopped (may be NULL); the editor then restores the scene
} GameModule;

// The module the editor hosts. A game defines it to plug itself in. If no object file of the
// program defines it, the linker takes the engine's default from libengine.a (default_module.c):
// it edits the project's main scene and plays it with the Play_* functions and player.exe.
const GameModule *GameModule_Get(void);

#endif
