// Editor: material files (.mat) edited in the Inspector. Double-click one in the Assets dock, or pick
// Edit in a Material property's "..." menu (New material... asks where to save one). A map's "..."
// button opens a file window; an image from outside the project is copied into textures/. Changes show in the viewport at once and are saved to the
// file when the mouse is released (not part of the scene's undo; Revert goes back to the file as it was
// when opened). Selecting another node goes back to the node inspector.
#include "editor.h"

static char editRel[OBJ_NAME] = "";         // the file being edited, "" if none
static MaterialFile cur, applied, original;
static bool unsaved = false;
static int openSel = -1;                    // the selection when it opened: a new selection closes it
static float matScroll = 0;
static char shownProblem[OBJ_NAME + 96];   // the texture problem last logged, so each is logged once

static void Flush(void)
{
    if (!editRel[0] || !unsaved) return;
    if (Mat_WriteFile(editRel, &cur)) { Mat_ApplyFile(editRel, &cur); unsaved = false; }
    else Log(LOG_ERR_C, "Could not save %s/%s.", Data_Dir(), editRel);
}

void MatEdit_Close(void)
{
    Flush();
    editRel[0] = 0;
}

void MatEdit_Open(const char *rel)
{
    if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the path is too long (at most %d characters).", rel, OBJ_NAME - 1); return; }
    MatEdit_Close();
    bool exists = Data_FileExists(Data_Path(rel));
    if (!Mat_ReadFile(rel, &cur) && exists)
    {
        Log(LOG_ERR_C, "%s could not be read (see the log): not opened, so it is not saved over.", rel);
        return;
    }
    snprintf(editRel, sizeof(editRel), "%s", rel);
    if (!exists) Log(LOG_WARN_C, "%s/%s not found: editing a new material (saved on the first change).", Data_Dir(), rel);
    applied = original = cur;
    unsaved = false;
    shownProblem[0] = 0;
    Mat_Load(rel);                      // loaded (with its textures) even when nothing uses it yet, so problems show
    openSel = sel;
    matScroll = 0;
    Log(LOG_INFO_C, "Editing material %s in the Inspector", rel);
}

bool MatEdit_Active(void)
{
    if (editRel[0] && sel != openSel) MatEdit_Close();      // another node was selected
    return editRel[0] != 0;
}

const char *MatEdit_Path(void) { return editRel; }

// A name for a file from text (a node's name): letters, digits and '-' kept, the rest '_'
static void FileNameFrom(const char *text, const char *fallback, char *out, int size)
{
    int n = 0;
    for (const char *s = text ? text : ""; *s && n < size - 1 && n < 24; s++) out[n++] = (isalnum((unsigned char)*s) || *s == '-') ? (char)tolower((unsigned char)*s) : '_';
    out[n] = 0;
    if (!n) snprintf(out, size, "%s", fallback);
}

// Without file dialogs: materials/<name>.mat, numbered past the files already there
static bool NewNumbered(const char *name, const MaterialFile *f, char *outRel)
{
    for (int k = 1; k < 100; k++)
    {
        char rel[OBJ_NAME];
        if (k == 1) snprintf(rel, sizeof(rel), "materials/%s.mat", name);
        else snprintf(rel, sizeof(rel), "materials/%s_%d.mat", name, k);
        if (FileExists(Data_Path(rel))) continue;
        if (!Mat_WriteFile(rel, f)) break;
        snprintf(outRel, OBJ_NAME, "%s", rel);
        return true;
    }
    return false;
}

bool MatEdit_New(const char *base, char *outRel)
{
    char name[OBJ_NAME];
    FileNameFrom(base, "material", name, sizeof(name));
    MaterialFile f;
    Mat_FileDefaults(&f);
    if (!Os_HasFileDialogs())
    {
        if (NewNumbered(name, &f, outRel)) { Log(LOG_OK_C, "Created %s/%s", Data_Dir(), outRel); return true; }
        Log(LOG_ERR_C, "Could not create a material file in %s/materials.", Data_Dir());
        return false;
    }
    char dir[DATA_PATH_MAX], file[DATA_PATH_MAX], rel[DATA_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", Data_Path("materials"));
    if (!DirectoryExists(dir)) MakeDirectory(dir);
    if (!Os_SaveFile(GetWindowHandle(), "Save the new material", dir, TextFormat("%s.mat", name), "Material", Mat_Extensions[0], file, sizeof(file)))
    {
        Log(LOG_INFO_C, "New material cancelled.");
        return false;
    }
    if (!Data_RelativePath(file, rel, sizeof(rel))) { Log(LOG_ERR_C, "%s is outside the project folder (%s): save materials inside it.", file, Data_Dir()); return false; }
    if (!IsFileExtension(rel, Mat_Extensions[0])) strncat(rel, Mat_Extensions[0], sizeof(rel) - strlen(rel) - 1);
    if (strlen(rel) >= OBJ_NAME) { Log(LOG_ERR_C, "%s: the path is too long (at most %d characters from the project folder).", rel, OBJ_NAME - 1); return false; }
    if (!Mat_WriteFile(rel, &f)) { Log(LOG_ERR_C, "Could not write %s/%s.", Data_Dir(), rel); return false; }
    Mat_ApplyFile(rel, &f);             // a file that was replaced: its material starts over too
    snprintf(outRel, OBJ_NAME, "%s", rel);
    Log(LOG_OK_C, "Created %s/%s", Data_Dir(), rel);
    return true;
}

// Copies file (outside the project) into textures/, under its own name or a numbered one; an identical
// copy already there is used as it is. outRel: its path in the project.
static bool CopyIntoProject(const char *file, char *outRel)
{
    int size = 0;
    unsigned char *data = LoadFileData(file, &size);
    if (!data) { Log(LOG_ERR_C, "Could not read %s.", file); return false; }
    char stem[64];
    snprintf(stem, sizeof(stem), "%s", GetFileNameWithoutExt(file));
    const char *ext = GetFileExtension(file);
    bool ok = false;
    MakeDirectory(Data_Path("textures"));
    for (int k = 1; k < 100 && !ok; k++)
    {
        char rel[OBJ_NAME];
        if (k == 1) snprintf(rel, sizeof(rel), "textures/%.60s%.6s", stem, ext ? ext : "");      // short enough for a path property
        else snprintf(rel, sizeof(rel), "textures/%.60s_%d%.6s", stem, k, ext ? ext : "");
        const char *dst = Data_Path(rel);
        if (FileExists(dst))
        {
            int n = 0;
            unsigned char *old = LoadFileData(dst, &n);
            bool same = old && n == size && memcmp(old, data, size) == 0;
            UnloadFileData(old);
            if (!same) continue;
            snprintf(outRel, OBJ_NAME, "%s", rel);
            ok = true;
            break;
        }
        if (!SaveFileData(dst, data, size)) break;
        snprintf(outRel, OBJ_NAME, "%s", rel);
        Log(LOG_OK_C, "Copied %s into the project as %s", GetFileName(file), rel);
        ok = true;
    }
    UnloadFileData(data);
    if (!ok) Log(LOG_ERR_C, "Could not copy %s into %s/textures.", file, Data_Dir());
    return ok;
}

bool MatEdit_PickTexture(const char *current, char *outRel)
{
    char start[DATA_PATH_MAX], file[DATA_PATH_MAX], rel[DATA_PATH_MAX];
    if (current && current[0] && DirectoryExists(GetDirectoryPath(Data_Path(current)))) snprintf(start, sizeof(start), "%s", GetDirectoryPath(Data_Path(current)));
    else if (DirectoryExists(Data_Path("textures"))) snprintf(start, sizeof(start), "%s", Data_Path("textures"));
    else snprintf(start, sizeof(start), "%s", Data_Dir());
    char exts[64] = "";
    for (int i = 0; i < 5; i++) { if (i) strcat(exts, ";"); strcat(exts, Mat_TextureExtensions[i]); }
    if (!Os_PickFile(GetWindowHandle(), "Choose a texture", start, "Images", exts, file, sizeof(file))) return false;
    if (!Data_RelativePath(file, rel, sizeof(rel))) return CopyIntoProject(file, outRel);
    if (strlen(rel) >= OBJ_NAME) { Log(LOG_ERR_C, "%s: the path is too long (at most %d characters from the project folder).", rel, OBJ_NAME - 1); return false; }
    snprintf(outRel, OBJ_NAME, "%s", rel);
    return true;
}

void DrawMaterialInspector(Rectangle r)
{
    float y = r.y + 6;
    // header: the file, then Back / Revert
    UI_RoundRect((Rectangle){ r.x + 10, y + 5, 16, 16 }, 8, ColorBrightness(cur.baseColor.a ? cur.baseColor : WHITE, -0.1f));
    UI_TextIn(GetFileName(editRel), (Rectangle){ r.x + 34, y, r.width - 40, 26 }, 15, COL_TEXT, 0);
    y += 26;
    UI_TextIn(TextFormat("Material file: %s%s", editRel, unsaved ? "  (saving...)" : ""), (Rectangle){ r.x + 12, y, r.width - 20, 18 }, 13, COL_DIM, 0);
    y += 22;
    // A map that would not load (missing, or a format raylib was built without) is said here, not only in the log
    const char *problem = Mat_FileProblem(editRel);
    if (problem)
    {
        UI_TextIn(problem, (Rectangle){ r.x + 12, y, r.width - 20, 18 }, 13, LOG_ERR_C, 0);
        if (UI_Hover((Rectangle){ r.x + 12, y, r.width - 20, 18 })) Tooltip(problem, GetMousePosition());
        if (strcmp(problem, shownProblem) != 0) { Log(LOG_ERR_C, "%s: %s", editRel, problem); snprintf(shownProblem, sizeof(shownProblem), "%s", problem); }
        y += 22;
    }
    else shownProblem[0] = 0;
    float bw = (r.width - 28)/2;
    bool back = UI_Button(0x6700, (Rectangle){ r.x + 10, y, bw, 26 }, sel >= 0 ? "Back to Node" : "Close", false);
    bool same = memcmp(&cur, &original, sizeof(cur)) == 0;
    if (UI_Button(0x6701, (Rectangle){ r.x + 18 + bw, y, bw, 26 }, "Revert", false) && !same) { cur = original; Log(LOG_INFO_C, "Reverted %s", editRel); }
    if (UI_Hover((Rectangle){ r.x + 18 + bw, y, bw, 26 })) Tooltip("Back to the values the file had when you opened it", GetMousePosition());
    y += 34;

    Rectangle area = { r.x, y, r.width, r.y + r.height - y };
    if (UI_Hover(area)) matScroll -= GetMouseWheelMove()*60;
    UI_PushClip(area);
    float cy = area.y - matScroll;
    static const char *const groups[] = { "base_color", "Base", "metallic", "Surface", "normal_map", "Detail", "emissive_color", "Glow", "tiling", "Textures", "alpha_mode", "Transparency" };
    for (int i = 0; i < Mat_FilePropCount; i++)
    {
        const PropDesc *p = &Mat_FileProps[i];
        for (int g = 0; g < 12; g += 2)
            if (strcmp(p->key, groups[g]) == 0)
            {
                UI_TextIn(groups[g + 1], (Rectangle){ area.x + 12, cy + 4, area.width - 20, 18 }, 13, COL_ACCENT, 0);
                cy += 24;
            }
        cy += Insp_PropRow(p, &cur, area.x, cy, area.width, 0x3000 + i, false, NULL) + 2;
    }
    cy += 6;
    UI_TextIn("Color and factors multiply their maps. ORM: occlusion, roughness, metallic in red, green, blue.", (Rectangle){ area.x + 12, cy, area.width - 20, 18 }, 13, COL_DIM, 0);
    cy += 20;
    UI_TextIn("Shapes repeat textures once a meter, times Tiling.", (Rectangle){ area.x + 12, cy, area.width - 20, 18 }, 13, COL_DIM, 0);
    cy += 24;
    UI_PopClip();
    float content = cy + matScroll - area.y;
    matScroll = Clamp(matScroll, 0, fmaxf(0, content - area.height + 20));

    // live preview, saved once the mouse lets go (a slider drag writes the file once)
    if (memcmp(&cur, &applied, sizeof(cur)) != 0) { Mat_ApplyFile(editRel, &cur); applied = cur; unsaved = true; }
    if (unsaved && !IsMouseButtonDown(MOUSE_BUTTON_LEFT) && !UI_IsTyping()) Flush();
    if (back) MatEdit_Close();
}
