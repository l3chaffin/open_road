// Shared by the scene files (scene*.c) and nothing else:
//   scene.c        object storage, per-object geometry, transforms and bounds
//   scene_class.c  the class and component registries, components of an object
//   scene_draw.c   world settings from the game, chunked batching, Scene_Sync, drawing, picking
#ifndef SCENE_INTERNAL_H
#define SCENE_INTERNAL_H
#include "internal.h"

typedef struct ObjCache {
    ObjGeometry geo;
    BoundingBox bounds;
    bool hasGeom, keyValid;
    bool geoDropped;            // geo.mesh was freed once batched into its chunk (hasGeom and bounds stay): Scene_Geometry rebuilds it
    unsigned long long key;     // hash of the class and all component data
    Matrix world;
    // pos, rot and scale as a matrix: rebuilt only when one of them changes (most nodes never move)
    Matrix local;
    Vector3 localPos, localRot, localScale;
    bool localValid;
    float snapAccum;
    int stamp;
    bool effVisible;
    int chunk;
    bool inChunk, chunkCast;
    Matrix chunkWorld;
    // Moving objects are drawn on their own, so a chunk is not rebuilt every frame
    Matrix lastWorld;
    bool worldSeen, movedLast;  // movedLast: it moved in the sync before
    int movedAt;                // frameStamp of the last sync that moved it (after moving in the one before too)
    bool dynamic, dynCast;
    Mesh *dynMesh;              // uploaded copy of geo.mesh while dynamic, one mesh per material
    int *dynMat;                // their materials
    int dynCount;
    // Blended (alpha blend material) parts: never batched, drawn at the object's transform after the
    // opaque scene, objects sorted back to front (Scene_DrawBlended)
    Mesh *blendMesh;
    int *blendMat;
    int blendCount;
    bool blendBuilt;            // blendMesh matches geo.mesh (it may have no blended parts)
    // Instancing (scene_instance.c): its model's group + 1 (0: none), and whether the group draws it
    int inst;
    bool instanced;
} ObjCache;
#define DYNAMIC_SYNCS 60        // an object that has not moved for this many syncs goes back into its chunk

// scene.c
extern Object sceneObjs[MAX_OBJECTS];
extern ObjCache sceneCache[MAX_OBJECTS];
extern int sceneObjCount;
extern int sceneFrameStamp;                 // goes up in Scene_Sync
void Scene_BuildGeometry(int id);
void Scene_FreeGeometry(ObjCache *c);       // frees the kept geometry and the glowing parts
// The object's local geometry, rebuilt from its components if Scene_Sync dropped the kept copy.
// Builds are a pure function of the geometry key (seeded scripts), so the rebuild matches its chunk.
const MeshBuilder *Scene_Geometry(int id);
unsigned long long Scene_GeometryKey(const Object *o);
bool Scene_CastsShadow(const Object *o);
bool Scene_DrawsGeometry(const Object *o);
void Scene_ComputeWorld(int id, int depth);

// scene_class.c
bool Scene_PickBox(const Object *o, BoundingBox *out);
size_t Comp_Size(int type);
bool Obj_Builds(const Object *o);

// scene_draw.c helpers shared with scene_instance.c
BoundingBox Scene_WorldBox(BoundingBox b, Matrix m);    // the world box around a local box under m
bool Scene_TooSmallToCast(float size);                  // the shadow map being drawn leaves out casters this size
int Scene_UploadOpaqueParts(const MeshBuilder *g, Mesh **mesh, int **mat);   // one GPU mesh per non-blended material

// scene_instance.c (Scene_Sync calls Count, then Takes per object, then Finish; Scene_Draw calls Draw)
void Inst_Count(void);          // groups the nodes that can be instances
bool Inst_Takes(int id);        // its group draws it (enough members)
void Inst_Finish(void);         // builds groups' GPU copies, gathers the members' matrices
void Inst_Draw(Vector3 camPos, bool shadow);
void Inst_FreeAll(void);        // Scene_ClearChunks
int Inst_LodTriangles(const char *path, int level);     // triangles of a group's level (tests), 0 if none

// scene_draw.c
void Scene_ClearChunks(void);               // Scene_Clear: frees and empties every chunk
void Scene_DropDynamic(ObjCache *c);        // frees an object's unbatched (moving) meshes
void Scene_DropBlend(ObjCache *c);          // frees an object's blended meshes

#endif
