// Open Road: the game built on the engine (world, classes, characters, cars, session)
#ifndef GAME_H
#define GAME_H

#include "engine.h"

#define SCENE_FILE      DATA_DIR "/world.scene"

#define WORLD_HALF     300.0f     // terrain spans [-WORLD_HALF, WORLD_HALF]
#define WATER_LEVEL     -3.0f
#define ROAD_HALF_WIDTH 5.0f
#define GRAVITY         20.0f

// ----------------------------------------------------------------------------
// World: terrain, road, water, clouds (world.c)
// ----------------------------------------------------------------------------
void World_Init(void);
void World_Shutdown(void);
float World_Height(float x, float z);
Vector3 World_Normal(float x, float z);
float World_RoadDistance(float x, float z);
Vector3 World_RoadPoint(int i, Vector2 *tangent);     // sample i of the road centerline
int World_RoadSamples(void);
float World_RoadArc(int i);
Vector3 World_RoadStart(float *headingOut);
bool World_FreeSpot(float x, float z, float minRoad, float minH, float minNy);
float World_Fbm(float x, float z);
void World_DrawOpaque(void);
void World_DrawTransparent(float night);

// ----------------------------------------------------------------------------
// Game components and classes (classes.c)
// ----------------------------------------------------------------------------
// Component types, registered in this order after the engine's (Model, Script, Shape, Light,
// ProceduralMesh, Collider). Scenery (trees, rocks, houses, lamps...) is not hard-coded: it is
// prefabs built from the engine's basic nodes, with a Prop component on the root for ground snapping
// and an engine Collider for collision. Rocks and flowers are ProceduralMesh nodes built by
// scripts/rock.lua and scripts/flowers.lua.
enum {
    COMP_ENVIRONMENT = COMP_ENGINE_COUNT, COMP_PROP, COMP_CHARACTER, COMP_CAR, COMP_GAME_END
};

// Classes, registered after the engine's: only the world's singletons. Everything else is a
// prefab whose nodes are engine classes (Node3D, Model, Shape, Light, ProceduralMesh) with components.
enum { CLS_ENVIRONMENT = CLS_ENGINE_COUNT, CLS_TERRAIN, CLS_ROAD, CLS_GAME_END };

// Component data
typedef struct EnvData { float startHour, dayMinutes, fogDensity, sunIntensity, ambientIntensity; bool timeFlows; } EnvData;
typedef struct PropData { bool snap, castShadow; } PropData;   // scenery: ground snap, shadow
typedef struct CharacterData {
    Color skin, shirt, shirtStripe, pants, shoes, hair;
    float walkSpeed, runSpeed, jumpVel;
    bool airborne;                        // runtime property, set by the script
    float animSpeed, animPhase;           // walk cycle (Character_Animate), not properties
} CharacterData;
typedef struct CarData {
    Color paint; float topSpeed, accel, grip; bool headlights;
    // Runtime properties: set by the car's script every frame, read by the renderer and the HUD
    float steer, wheelSpin, bodyPitch, bodyRoll, suspY, speed;
    bool braking, airborne, driven;
} CarData;

// Each returns NULL if the object does not have the component
#define ENV_DATA(o)     OBJ_COMP(o, COMP_ENVIRONMENT, EnvData)
#define PROP_DATA(o)    OBJ_COMP(o, COMP_PROP, PropData)
#define CHARACTER_DATA(o) OBJ_COMP(o, COMP_CHARACTER, CharacterData)
#define CAR_DATA(o)     OBJ_COMP(o, COMP_CAR, CarData)

void Classes_Register(void);              // registers components, classes and the scene hooks (ground, sync)
void Classes_GenerateDefault(void);       // fills the scene with the default world
void Classes_WriteDefaultPrefabs(void);   // writes game_files/prefabs/*.prefab files that are missing
const EnvData *Game_Environment(void);    // the scene's WorldEnvironment settings, or NULL

// ----------------------------------------------------------------------------
// Characters (player.c) and cars (car.c): drawn by their components' draw hooks and moved by
// Lua scripts (game_files/scripts/player.lua, car.lua). The default ones are prefabs.
// ----------------------------------------------------------------------------
void Character_Draw(const Object *o, const void *data, Matrix world);    // Character component draw hook
void Character_ResetAnimation(void);
void Character_Animate(float dt);         // walk cycle from how each Character node moved (after Scene_Sync)

void Car_Draw(const Object *o, const void *data, Matrix world);          // Car component draw hook
void Car_AddLights(Env *env);             // headlights and taillights of every visible Car node
Vector3 Car_RestRotation(float x, float z, float yaw, float *lift);      // parked on the terrain: rotation in degrees

// ----------------------------------------------------------------------------
// Game session (session.c) - used by the standalone game and the editor's play mode
// ----------------------------------------------------------------------------
typedef struct GameSession {
    int follow;                           // node the camera follows (set by scripts with game.follow)
    float camYaw, camPitch, camDist, camIdle;
    Vector3 camTarget;
    Camera3D cam;
    float timeOfDay;
    bool timePaused;
    bool cursorLocked;
} GameSession;
void Game_Init(void);                     // registers classes, builds the world (window must exist)
void Game_Shutdown(void);
Env Game_MakeEnv(float hour);
void Game_RenderView(Camera3D cam, Rectangle view, Env *env, Vector3 shadowCenter);
void Game_Begin(GameSession *g);                   // also starts node scripts
void Game_End(GameSession *g);                     // stops node scripts
void Game_Update(GameSession *g, float dt, bool input);   // runs scripts and Scene_Sync
void Game_Render(GameSession *g, Rectangle view);

#endif
