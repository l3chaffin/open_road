// Shared by the world files (world*.c) and nothing else:
//   world.c             noise, the terrain and path caches, World_Update
//   world_terrain.c     height queries and building terrain surfaces
//   world_path.c        sampling paths, path queries, road meshes
//   world_env.c         the environment, water and clouds (Scene_DrawTransparent)
//   world_components.c  the Terrain, Path, Water and WorldEnvironment components and classes
#ifndef WORLD_INTERNAL_H
#define WORLD_INTERNAL_H
#include "internal.h"

#define MAX_TERRAINS    8
#define MAX_PATHS       64
#define SMOOTH_PASSES   6
#define HASH0 1469598103934665603ull
typedef struct TerrainState {
    bool used;
    int id;
    unsigned long long baseKey, finalKey;
    int n;                      // vertices per side
    float x0, z0, y0, step;     // corner, the node's height, cell size
    float *base;                // heights from the file, relative to y0
    float *h;                   // world heights of the surface (after paths); NULL until built
    float hMin, hMax;
    Mesh mesh;
} TerrainState;
typedef struct PathState {
    bool used;
    int id;
    unsigned long long key, meshKey;
    PathData d;                 // the values it was sampled with
    int count;
    Vector3 *p;                 // samples; y is the path's height
    float *s;                   // meters along the path at each sample
    float length;
    Mesh mesh;
} PathState;

// world.c
extern TerrainState worldTerrains[MAX_TERRAINS];
extern PathState worldPaths[MAX_PATHS];
unsigned long long World_Hash(unsigned long long h, const void *p, size_t n);   // FNV-1a, start with HASH0
void World_FreePathMesh(PathState *p);
TerrainState *World_TerrainOf(int id);      // the cache of terrain node id, NULL if none
PathState *World_PathOf(int id);            // the cache of path node id, NULL if none

// world_terrain.c
bool World_BaseHeightAt(float x, float z, float *h);       // before paths flattened the terrain
Vector3 World_TerrainNormal(float x, float z);
void World_BuildBase(TerrainState *t, const Object *o, const TerrainData *td);
void World_BuildSurface(TerrainState *t, const Object *o, const TerrainData *td);

// world_path.c
int World_ControlPoints(int id, Vector3 *out, int max);
void World_Resample(PathState *ps, const PathData *d, const Vector3 *pts, int m);
int World_Segments(const PathState *ps);
float World_SegClosest(const PathState *ps, int k, float x, float z, float *tOut);
float World_FlattenFull(const PathData *d);
void World_BuildRoad(PathState *ps);

#endif
