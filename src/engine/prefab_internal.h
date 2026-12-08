// Shared by the scene file and prefab files (prefab*.c, scene_text.c) and nothing else:
//   scene_text.c       the text format: writing nodes and properties, parsing files into a Doc
//   prefab.c           prefab templates (cached .prefab files), saving prefab and scene files, Scene_Load
//   prefab_instance.c  instances in the scene: overrides, reloading, instantiate, revert, unpack
#ifndef PREFAB_INTERNAL_H
#define PREFAB_INTERNAL_H
#include "internal.h"
#include <stdarg.h>

typedef struct Out { char *s; int len, cap; } Out;
typedef struct Doc {
    Object *n;
    int *fileId;        // the node's id in the file (-1: a prefab part)
    int *par;           // parent: a file id until DocResolve, then an index into n (-1: none)
    int *owner;         // parts: index of their instance root; -1 otherwise
    bool *parIsFile;
    int count, cap, depth;
    int format;         // from the "[scene format=N]" line (0: none); a newer format than the engine's stops the parse
} Doc;
// A part's path in its prefab: node names from the instance root down, joined by '/'
#define PART_PATH_MAX (OBJ_NAME*8)

typedef struct Template {
    char path[OBJ_NAME];
    bool ok;
    Object *nodes;      // nodes[0] is the root; parent fields are indices into nodes
    int count;
    long modTime;
} Template;

// scene_text.c: text output (to a growing string; files are written from it in one go)
void Text_Outf(Out *o, const char *fmt, ...);
bool Text_WriteOut(const char *path, const Out *o);
void Text_FullPath(const char *rel, char *out, int size);     // the data folder + rel
bool Text_PropSame(const PropDesc *p, const void *a, const void *b);
bool Text_CompPropSame(int type, const PropDesc *p, const void *a, const void *b);
int Text_WriteClassProps(Out *o, const Object *obj, int cls, const Object *base, const char *skip);
int Text_WriteComps(Out *o, const Object *obj, const Object *base);
// scene_text.c: parsed documents
void Text_DocFree(Doc *d);
void Text_Parse(Doc *d, char *text);
void Text_DocResolve(Doc *d);

// prefab.c
extern Template prefabTpl[MAX_PREFABS];
extern int prefabTplCount;
void Prefab_ClearTemplates(void);
Template *Prefab_GetTemplate(const char *path, int depth);
const Object *Prefab_TemplateNode(const char *path, int src);

// prefab_instance.c
void Prefab_WriteInstance(Out *o, int id, int fileId, int fileParent, float order, bool rootOnly);
void Prefab_WritePlain(Out *o, const Object *obj, int fileId, int fileParent, float order);
int Prefab_Reload(int fresh);

#endif
