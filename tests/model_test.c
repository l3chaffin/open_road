// Model test (engine only): glb import, materials (textures, colors, UVs), OBJ, the placeholder for missing files,
// hot reload and the file list.
#include "engine.h"
#include "test.h"

static Vector3 Size(const ModelRes *r) { return Vector3Subtract(r->bounds.max, r->bounds.min); }


static int Materials(const ModelRes *r, int *out, int max)   // distinct materials of the model's triangles
{
    int n = 0;
    for (int t = 0; t < r->mesh.count/3; t++)
    {
        int m = MB_TriMaterial(&r->mesh, t), f = 0;
        for (int j = 0; j < n; j++) if (out[j] == m) f = 1;
        if (!f && n < max) out[n++] = m;
    }
    return n;
}

int main(void)
{
    Test_Open("model_test");
    const ModelRes *w = Res_Model("models/windmill.glb");
    CHECK(w->ok && w->meshCount > 0 && w->triangleCount > 0, "windmill.glb loads");
    // Its materials: a palette-textured body (nearest filtering, real UVs) and plain-colored sails
    int mats[8], nm = Materials(w, mats, 8), textured = -1, colored = -1;
    for (int k = 0; k < nm; k++)
    {
        const MaterialRes *mr = Mat_Get(mats[k]);
        if (mr->baseTex.id) textured = mats[k];
        else if (mats[k] != 0 && (mr->baseColor.r != 255 || mr->baseColor.g != 255 || mr->baseColor.b != 255)) colored = mats[k];
    }
    CHECK(nm >= 2 && textured > 0 && colored > 0, "windmill keeps its materials (%d, textured %d, colored %d)", nm, textured, colored);
    CHECK(strncmp(Mat_Get(textured)->name, "models/windmill.glb#", 20) == 0, "material named after its file ('%s')", Mat_Get(textured)->name);
    float uvMin = 1e9f, uvMax = -1e9f;
    for (int t = 0; t < w->mesh.count/3; t++)
        if (MB_TriMaterial(&w->mesh, t) == textured)
            for (int c = 0; c < 3; c++) { float u = w->mesh.uv[(t*3 + c)*2]; uvMin = fminf(uvMin, u); uvMax = fmaxf(uvMax, u); }
    CHECK(uvMax > uvMin, "textured triangles keep their UVs (%.2f..%.2f)", uvMin, uvMax);
    int before = Mat_Count();           // loading the file again keeps its materials' ids and adds none
    Res_Clear();
    w = Res_Model("models/windmill.glb");
    int again[8], na = Materials(w, again, 8);
    CHECK(Mat_Count() == before && na == nm && memcmp(again, mats, sizeof(int)*nm) == 0 && Mat_Get(textured)->baseTex.id, "a reload keeps the material ids (%d -> %d)", before, Mat_Count());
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
