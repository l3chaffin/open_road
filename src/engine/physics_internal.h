// Internal to the physics files (physics.c, character.c, joints.c, ragdoll.c): the play session's Box3D world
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

// The node whose body holds node id: the nearest at or above it with a body. -1: none, or (with
// *wait set) one of them is new and gets its body next frame.
int Physics_NodeBody(int id, bool *wait);
b3BodyId Physics_Body(int bodyNode);             // the body of a node Physics_NodeBody returned
b3Quat Physics_Quat(Quaternion q);
// While playing: a body switched between dynamic and kinematic where it is (a dynamic one keeps
// its velocity; the node's local transform is the caller's to set to match)
void Physics_SetBodyType(int id, int type);
void Physics_SetGroup(int id, int group);        // Box3D group of the body's shapes (negative: never collide with each other)
void Physics_Suspend(int id, bool on);           // the body takes no part in the world while on
Quaternion Physics_RlQuat(b3Quat q);

// joints.c, called by physics.c
void Joints_Begin(void);                         // the world exists and has its bodies: make the joints
void Joints_Follow(void);                        // each frame, after the bodies follow the scene
void Joints_AfterStep(void);                     // after each step: joints pulled too hard break
void Joints_Dispatch(void);                      // after the steps: on_joint_break hooks
void Joints_End(void);                           // before the world is destroyed

// ragdoll.c, for joints.c: node id's world transform in its model's rest pose (a ragdoll part); false if not a part
bool Ragdoll_RestWorld(int id, Matrix *out);

// character.c, called by physics.c
void Character_Begin(void);                      // forget every character's state (a session starts or ends)
// The capsule of node id's CharacterController in the node's space (feet at the origin)
b3Capsule Character_Capsule(const CharacterData *cd);

#endif
