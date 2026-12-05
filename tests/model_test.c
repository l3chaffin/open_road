// Model test (engine only): glb import, vertex colors, OBJ, the placeholder for missing files,
// hot reload and the file list.
#include "engine.h"
#include "test.h"

static Vector3 Size(const ModelRes *r) { return Vector3Subtract(r->bounds.max, r->bounds.min); }

static int Colors(const ModelRes *r)       // distinct vertex colors (up to 32)
{
    unsigned int seen[32]; int n = 0;
    for (int i = 0; i < r->mesh.count && n < 32; i++)
    {
        unsigned char *c = &r->mesh.col[i*4];
        unsigned int k = c[0] << 16 | c[1] << 8 | c[2];
        int f = 0; for (int j = 0; j < n; j++) if (seen[j] == k) f = 1;
        if (!f) seen[n++] = k;
    }
    return n;
}

int main(void)
{
    Test_Open("model_test");
    const ModelRes *w = Res_Model("models/windmill.glb");
    CHECK(w->ok && w->meshCount > 0 && w->triangleCount > 0, "windmill.glb loads");
    CHECK(Colors(w) > 1, "windmill keeps its material colors");
    CHECK(fabsf(w->bounds.min.y) < 0.01f, "models stand on y = 0 (min.y %.2f)", w->bounds.min.y);
    CHECK(Res_Model("models/crate.glb")->ok, "crate.glb loads");
    CHECK(Res_Model("models/windmill.glb") == w, "the cache returns the same model");

    // OBJ: export a mesh and import it again
    Mesh m = GenMeshCylinder(0.5f, 2, 8);
    ExportMesh(m, Data_Path("models/_test.obj"));
    UnloadMesh(m);
    const ModelRes *o = Res_Model("models/_test.obj");
    CHECK(o->ok && fabsf(Size(o).y - 2) < 0.01f && fabsf(Size(o).x - 1) < 0.01f, "OBJ import (%.2f x %.2f)", Size(o).x, Size(o).y);

    // Missing or empty paths give a placeholder instead of failing
    const ModelRes *miss = Res_Model("models/missing.glb");
    CHECK(!miss->ok && miss->triangleCount > 0, "placeholder for a missing file");
    CHECK(!Res_Model("")->ok, "empty path");

    // Hot reload: rewrite the OBJ with a different mesh (file times have 1 s resolution on some systems)
    int v = o->version;
    WaitTime(1.2);
    m = GenMeshCube(3, 3, 3);
    ExportMesh(m, Data_Path("models/_test.obj"));
    UnloadMesh(m);
    WaitTime(1.2);
    CHECK(Res_PollChanges() >= 1, "the changed file is noticed");
    o = Res_Model("models/_test.obj");
    CHECK(o->version > v && fabsf(Size(o).y - 3) < 0.01f, "reloaded mesh (size %.2f)", Size(o).y);

    char files[16][OBJ_NAME];
    int n = Res_ListFiles(Res_ModelExtensions, 3, files, 16), found = 0;
    for (int i = 0; i < n; i++) if (strcmp(files[i], "models/_test.obj") == 0) found = 1;
    CHECK(found, "Res_ListFiles lists the new file (%d files)", n);

    remove(Data_Path("models/_test.obj"));
    WaitTime(1.1);
    Res_PollChanges();
    CHECK(!Res_Model("models/_test.obj")->ok, "a deleted file becomes a placeholder");
    Res_Clear();
    CHECK(Res_ModelCount() == 0, "Res_Clear empties the cache");
    return Test_Close("model_test");
}
