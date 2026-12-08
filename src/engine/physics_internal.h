// Internal to the physics files (physics.c, character.c): the play session's Box3D world
#ifndef PHYSICS_INTERNAL_H
#define PHYSICS_INTERNAL_H

#include "internal.h"
#include "box3d/box3d.h"

static inline b3Vec3 B3(Vector3 v) { return (b3Vec3){ v.x, v.y, v.z }; }
static inline Vector3 V3(b3Vec3 v) { return (Vector3){ v.x, v.y, v.z }; }

b3WorldId Physics_World(void);                   // valid while Physics_Running()
int Physics_ShapeNode(b3ShapeId s);              // the node a shape was made for (-1: the ground)
bool Physics_ShapeIsDynamic(b3ShapeId s);        // the shape's body is dynamic
int Physics_ShapeBody(b3ShapeId s);              // the node of the shape's body (-1: none or the ground)

// character.c, called by physics.c
void Character_Begin(void);                      // forget every character's state (a session starts or ends)
// The capsule of node id's CharacterController in the node's space (feet at the origin)
b3Capsule Character_Capsule(const CharacterData *cd);

#endif
