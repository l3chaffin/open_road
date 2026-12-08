// Editor: the Assets dock, a file browser for the project folder.
//   Click selects, double-click opens (see OpenAsset), right-click shows a menu.
//   Drag a model, sound or prefab onto the viewport to place it under the mouse.
//   Typing in the filter searches the whole project.
#include "editor.h"

enum { AK_DIR, AK_SCENE, AK_PREFAB, AK_UI, AK_MODEL, AK_SOUND, AK_SCRIPT, AK_IMAGE, AK_SEQ, AK_MAT, AK_OTHER };
typedef struct Asset { char name[96]; char rel[DATA_PATH_MAX]; int kind; } Asset;
#define MAX_ASSETS 1024
#define THUMB_MAX 64

static Asset assets[MAX_ASSETS];
static int assetCount;
static char curDir[DATA_PATH_MAX] = "";     // relative to the data folder; "" is the folder itself
static char filter[64] = "", scannedFilter[64] = "";
static char scannedDir[DATA_PATH_MAX] = "\x01";
static double scanTime = -100;
static char selRel[DATA_PATH_MAX] = "";
static float scroll = 0;
static double lastClick = 0; static char lastClickRel[DATA_PATH_MAX] = "";
static int pressIdx = -1, dragIdx = -1;
static Vector2 pressPos;
static char menuRel[DATA_PATH_MAX];
static int menuKind;
static Asset dragAsset;                     // copied, so a rescan while dragging does not change it

// Image thumbnails of the folder on show (unloaded when it changes)
typedef struct Thumb { char rel[DATA_PATH_MAX]; Texture2D tex; } Thumb;
static Thumb thumbs[THUMB_MAX];
static int thumbCount;

static const char *KindName(int k)
{
    static const char *names[] = { "Folder", "Scene", "Prefab", "UI layout", "Model", "Sound", "Script", "Image", "Sequence", "Material", "File" };
    return names[k];
}

static Color KindColor(int k)
{
    switch (k)
    {
        case AK_DIR:    return (Color){ 214, 170, 92, 255 };
        case AK_SCENE:  return (Color){ 130, 210, 120, 255 };
        case AK_PREFAB: return COL_PREFAB;
        case AK_UI:     return COL_UI_DOC;
        case AK_MODEL:  return COL_ACCENT;
        case AK_SOUND:  return (Color){ 92, 206, 196, 255 };
        case AK_SCRIPT: return (Color){ 232, 120, 150, 255 };
        case AK_IMAGE:  return (Color){ 200, 140, 230, 255 };
        case AK_SEQ:    return (Color){ 240, 120, 90, 255 };
        case AK_MAT:    return (Color){ 226, 196, 96, 255 };
        default:        return COL_DIM;
    }
}

static bool ExtIn(const char *ext, const char *const *list, int n)
{
    for (int i = 0; i < n; i++) if (ext && SameNoCase(ext, list[i], -1)) return true;
    return false;
}

static int KindOf(const char *path)
{
    const char *ext = GetFileExtension(path);
    if (!ext) return AK_OTHER;
    if (SameNoCase(ext, ".scene", -1)) return AK_SCENE;
    if (ExtIn(ext, Prefab_Extensions, 1)) return AK_PREFAB;
    if (ExtIn(ext, Ui_Extensions, 1)) return AK_UI;
    if (ExtIn(ext, Res_ModelExtensions, 3)) return AK_MODEL;
    if (ExtIn(ext, Audio_Extensions, 4)) return AK_SOUND;
    if (ExtIn(ext, Script_Extensions, 1)) return AK_SCRIPT;
    if (ExtIn(ext, Seq_Extensions, 1)) return AK_SEQ;
    if (ExtIn(ext, Mat_Extensions, 1)) return AK_MAT;
    static const char *const img[] = { ".png", ".jpg", ".jpeg", ".bmp", ".tga" };
    if (ExtIn(ext, img, 5)) return AK_IMAGE;
    return AK_OTHER;
}

// Files the browser leaves out: editor backups and the play session's copy of the scene
static bool Hidden(const char *rel)
{
    const char *name = GetFileName(rel);
    if (name[0] == '.') return true;
    const char *ext = GetFileExtension(name);
    if (ext && SameNoCase(ext, ".old", -1)) return true;
    return strcmp(rel, "editor_play.scene") == 0;
}

static bool Contains(const char *s, const char *f)
{
    int n = (int)strlen(f);
    for (; *s; s++) if (SameNoCase(s, f, n)) return true;
    return false;
}

static int CmpAsset(const void *a, const void *b)
{
    const Asset *x = a, *y = b;
    if ((x->kind == AK_DIR) != (y->kind == AK_DIR)) return x->kind == AK_DIR ? -1 : 1;
    for (const char *p = x->name, *q = y->name; ; p++, q++)
    {
        int c = tolower((unsigned char)*p) - tolower((unsigned char)*q);
        if (c || !*p) return c;
    }
}

static void FreeThumbs(void)
{
    for (int i = 0; i < thumbCount; i++) if (thumbs[i].tex.id) UnloadTexture(thumbs[i].tex);
    thumbCount = 0;
}

// The folder on show, or (with a filter) every matching file in the project
static void Scan(void)
{
    if (strcmp(scannedDir, curDir) != 0) { FreeThumbs(); scroll = 0; }
    snprintf(scannedDir, sizeof(scannedDir), "%s", curDir);
    snprintf(scannedFilter, sizeof(scannedFilter), "%s", filter);
    scanTime = GetTime();
    assetCount = 0;
    char dir[DATA_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", curDir[0] ? Data_Path(curDir) : Data_Dir());
    if (!DirectoryExists(dir)) { curDir[0] = 0; snprintf(dir, sizeof(dir), "%s", Data_Dir()); }
    bool search = filter[0] != 0;
    FilePathList list = search ? LoadDirectoryFilesEx(Data_Dir(), NULL, true) : LoadDirectoryFiles(dir);
    size_t skip = strlen(Data_Dir()) + 1;
    for (unsigned int i = 0; i < list.count && assetCount < MAX_ASSETS; i++)
    {
        const char *p = list.paths[i];
        if (strlen(p) <= skip || strlen(p) - skip >= DATA_PATH_MAX) continue;
        Asset *a = &assets[assetCount];
        snprintf(a->rel, sizeof(a->rel), "%s", p + skip);
        for (char *s = a->rel; *s; s++) if (*s == '\\') *s = '/';
        snprintf(a->name, sizeof(a->name), "%s", GetFileName(a->rel));
        if (Hidden(a->rel) || (search && !Contains(a->name, filter))) continue;
        a->kind = IsPathFile(p) ? KindOf(a->rel) : AK_DIR;
        assetCount++;
    }
    UnloadDirectoryFiles(list);
    qsort(assets, assetCount, sizeof(Asset), CmpAsset);
}

static void EnterDir(const char *rel)
{
    snprintf(curDir, sizeof(curDir), "%s", rel);
    filter[0] = 0;
    selRel[0] = 0;
    UI_ClearFocus();
}

static void GoUp(void)
{
    char *s = strrchr(curDir, '/');
    if (s) *s = 0; else curDir[0] = 0;
    selRel[0] = 0;
}

// A thumbnail for an image file, loaded on first sight (at most one a frame)
static Texture2D *ThumbFor(const char *rel, bool *loadedThisFrame)
{
    for (int i = 0; i < thumbCount; i++) if (strcmp(thumbs[i].rel, rel) == 0) return thumbs[i].tex.id ? &thumbs[i].tex : NULL;
    if (*loadedThisFrame || thumbCount == THUMB_MAX) return NULL;
    *loadedThisFrame = true;
    Thumb *t = &thumbs[thumbCount++];
    snprintf(t->rel, sizeof(t->rel), "%s", rel);
    Image img = LoadImage(Data_Path(rel));
    t->tex = (Texture2D){ 0 };
    if (img.data)
    {
        float k = fminf(1.0f, 128.0f/fmaxf((float)img.width, (float)img.height));
        if (k < 1.0f) ImageResize(&img, (int)fmaxf(1, img.width*k), (int)fmaxf(1, img.height*k));
        t->tex = LoadTextureFromImage(img);
        SetTextureFilter(t->tex, TEXTURE_FILTER_BILINEAR);
        UnloadImage(img);
    }
    return t->tex.id ? &t->tex : NULL;
}

// A folder, or a page with a folded corner and a colored band with the extension
static void FileIcon(const Asset *a, Rectangle r, bool *loadedThisFrame)
{
    Color c = KindColor(a->kind);
    if (a->kind == AK_DIR)
    {
        float w = fminf(r.width, 52), h = w*0.74f;
        Rectangle body = { r.x + (r.width - w)/2, r.y + (r.height - h)/2 + 3, w, h };
        UI_RoundRect((Rectangle){ body.x, body.y - 6, w*0.42f, 10 }, 3, ColorBrightness(c, -0.3f));
        UI_RoundRect(body, 4, c);
        UI_RoundRect((Rectangle){ body.x, body.y + 6, w, h - 6 }, 4, ColorBrightness(c, 0.12f));
        return;
    }
    if (a->kind == AK_IMAGE)
    {
        Texture2D *t = ThumbFor(a->rel, loadedThisFrame);
        if (t)
        {
            float k = fminf(r.width/t->width, r.height/t->height);
            Rectangle dst = { r.x + (r.width - t->width*k)/2, r.y + (r.height - t->height*k)/2, t->width*k, t->height*k };
            DrawTexturePro(*t, (Rectangle){ 0, 0, (float)t->width, (float)t->height }, dst, (Vector2){ 0 }, 0, WHITE);
            DrawRectangleLinesEx(dst, 1, COL_BORDER);
            return;
        }
    }
    float h = fminf(r.height, 54), w = h*0.78f;
    Rectangle page = { r.x + (r.width - w)/2, r.y + (r.height - h)/2, w, h };
    const float fold = 11;
    DrawRectangleRec((Rectangle){ page.x, page.y, w - fold, h }, COL_PRESS);
    DrawRectangleRec((Rectangle){ page.x + w - fold, page.y + fold, fold, h - fold }, COL_PRESS);
    DrawTriangle((Vector2){ page.x + w - fold, page.y }, (Vector2){ page.x + w - fold, page.y + fold }, (Vector2){ page.x + w, page.y + fold }, COL_DIM);
    for (int i = 0; i < 3; i++) DrawRectangle((int)page.x + 6, (int)(page.y + 16 + i*6), (int)(w - 12 - (i == 2)*8), 2, COL_HOVER);
    Rectangle band = { page.x - 4, page.y + h - 19, w + 8, 15 };
    UI_RoundRect(band, 3, c);
    const char *ext = GetFileExtension(a->name);
    char label[8] = "";
    if (ext) { snprintf(label, sizeof(label), "%s", ext + 1); for (char *s = label; *s; s++) *s = (char)toupper((unsigned char)*s); }
    UI_TextIn(label, band, 11, COL_ON_ACCENT, 1);
}

static bool Placeable(int kind) { return kind == AK_MODEL || kind == AK_SOUND || kind == AK_PREFAB; }
static Vector2 ViewportMiddle(void) { return (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f }; }

static void AddToScene(const char *rel) { ImportFile(Data_Path(rel), ImportParent(), ViewportMiddle()); }

// Double-click: folders open, scenes, prefabs and UI layouts open in a tab, materials in the Inspector, models and sounds are
// placed in the middle of the viewport, other files open with the program Windows associates with them
static void OpenAsset(const char *rel, int kind)
{
    bool doc = kind == AK_SCENE || kind == AK_PREFAB || kind == AK_UI || kind == AK_SEQ || kind == AK_MAT;
    if (doc && strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the path is too long to open (at most %d characters).", rel, OBJ_NAME - 1); return; }
    switch (kind)
    {
        case AK_DIR: EnterDir(rel); break;
        case AK_SCENE: OpenDoc(rel, DOC_SCENE); break;
        case AK_PREFAB: OpenDoc(rel, DOC_PREFAB); break;
        case AK_UI: OpenDoc(rel, DOC_UI); break;
        case AK_SEQ: Timeline_Open(rel); break;
        case AK_MAT: MatEdit_Open(rel); break;
        case AK_MODEL: case AK_SOUND: AddToScene(rel); break;
        default: OpenDataFile(rel); break;
    }
}

static void ShowInExplorer(const char *rel)
{
    char full[DATA_PATH_MAX];
    snprintf(full, sizeof(full), "%s", Data_Path(rel));
    if (strpbrk(full, "\"%^")) { Log(LOG_ERR_C, "Cannot show %s: unusual characters in the name.", full); return; }
    for (char *s = full; *s; s++) if (*s == '/') *s = '\\';
    system(TextFormat("start \"\" explorer /select,\"%s\"", full));
}

// Right-click menu. Models, sounds and prefabs: Add to Scene first; Open edits a prefab in a tab and
// opens a model or sound with its Windows program.
static void ContextMenu(const Asset *a, Vector2 at)
{
    snprintf(menuRel, sizeof(menuRel), "%s", a->rel);
    menuKind = a->kind;
    static const char *place[] = { "Add to Scene", "Open", "Copy Path", "Show in Explorer" };
    static const char *other[] = { "Open", "Copy Path", "Show in Explorer" };
    if (Placeable(a->kind)) UI_OpenMenu(0x5100, at, place, 4);
    else UI_OpenMenu(0x5100, at, other, 3);
}

static void MenuResults(void)
{
    int r = UI_MenuResult(0x5100);
    if (r < 0) return;
    if (Placeable(menuKind)) { if (r == 0) { AddToScene(menuRel); return; } r--; }
    if (r == 0) { if (menuKind == AK_MODEL || menuKind == AK_SOUND) OpenDataFile(menuRel); else OpenAsset(menuRel, menuKind); }
    else if (r == 1) { SetClipboardText(menuRel); Log(LOG_INFO_C, "Copied %s", menuRel); }
    else if (r == 2) ShowInExplorer(menuRel);
}

// The path bar: the project folder, then each folder down to the one on show; clicking one goes there
static void PathBar(Rectangle r)
{
    const char *root = GetFileName(Data_Dir());
    float x = r.x;
    const char *s = curDir;
    for (int i = 0; ; i++)
    {
        char name[DATA_PATH_MAX], upTo[DATA_PATH_MAX];
        bool last;
        if (i == 0) { snprintf(name, sizeof(name), "%s", root[0] ? root : "project"); upTo[0] = 0; last = !curDir[0]; }
        else
        {
            const char *e = strchr(s, '/');
            int n = e ? (int)(e - s) : (int)strlen(s);
            snprintf(name, sizeof(name), "%.*s", n, s);
            snprintf(upTo, sizeof(upTo), "%.*s", (int)(s - curDir) + n, curDir);
            last = !e;
            s = e ? e + 1 : s + n;
        }
        float w = UI_TextWidth(name, 15) + 12;
        if (x + w > r.x + r.width) break;
        Rectangle b = { x, r.y, w, r.height };
        bool h = !last && UI_Hover(b);
        if (h) UI_RoundRect(b, 4, COL_HOVER);
        UI_TextIn(name, b, 15, last || h ? COL_TEXT : COL_DIM, 1);
        if (h && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) EnterDir(upTo);
        if (last) break;
        x += w;
        UI_TextIn("/", (Rectangle){ x, r.y, 10, r.height }, 15, COL_DIM, 1);
        x += 10;
    }
}

void DrawAssets(Rectangle r)
{
    if (strcmp(scannedDir, curDir) != 0 || strcmp(scannedFilter, filter) != 0 || GetTime() - scanTime > 2.0) Scan();

    // toolbar: up, refresh, the path (or the search's result count), the filter
    float ty = r.y + 6;
    if (UI_Button(0x5001, (Rectangle){ r.x + 6, ty, 28, 24 }, "<", false) && curDir[0]) GoUp();
    if (UI_Hover((Rectangle){ r.x + 6, ty, 28, 24 })) Tooltip("Up one folder (Backspace)", (Vector2){ r.x + 6, ty - 28 });
    if (UI_Button(0x5002, (Rectangle){ r.x + 38, ty, 28, 24 }, NULL, false)) Scan();
    {
        Vector2 c = { r.x + 52, ty + 12 };
        DrawRing(c, 5, 6.6f, 40, 330, 16, COL_TEXT);
        DrawTriangle((Vector2){ c.x + 3, c.y - 9 }, (Vector2){ c.x + 3, c.y - 2 }, (Vector2){ c.x + 8, c.y - 6 }, COL_TEXT);
        if (UI_Hover((Rectangle){ r.x + 38, ty, 28, 24 })) Tooltip("Refresh", (Vector2){ r.x + 38, ty - 28 });
    }
    float fw = fminf(220, r.width*0.3f);
    Rectangle fr = { r.x + r.width - fw - 6, ty, fw, 24 };
    UI_TextField(0x5003, fr, filter, sizeof(filter), "Search project");
    Rectangle pb = { r.x + 74, ty, fr.x - r.x - 84, 24 };
    if (filter[0]) UI_TextIn(TextFormat("%d match%s in the project", assetCount, assetCount == 1 ? "" : "es"), pb, 15, COL_DIM, 0);
    else PathBar(pb);

    // the grid
    Rectangle area = { r.x, r.y + 36, r.width, r.height - 36 };
    const float tw = 92, th = 88, gap = 4;
    int cols = (int)fmaxf(1, (area.width - 8 + gap)/(tw + gap));
    int rowsN = (assetCount + cols - 1)/cols;
    float content = rowsN*(th + gap) + 8;
    bool overArea = UI_Hover(area);
    if (overArea) scroll -= GetMouseWheelMove()*(th + gap);
    scroll = Clamp(scroll, 0, fmaxf(0, content - area.height));

    Vector2 m = GetMousePosition();
    bool loaded = false;
    int hoverIdx = -1;
    UI_PushClip(area);
    if (assetCount == 0) UI_TextIn(filter[0] ? "No files match." : "This folder is empty.", area, 15, COL_DIM, 1);
    for (int i = 0; i < assetCount; i++)
    {
        float x = area.x + 6 + (i % cols)*(tw + gap), y = area.y + 2 + (i/cols)*(th + gap) - scroll;
        if (y + th < area.y || y > area.y + area.height) continue;
        const Asset *a = &assets[i];
        Rectangle t = { x, y, tw, th };
        bool h = UI_Hover(t);
        bool selected = strcmp(selRel, a->rel) == 0;
        if (selected) { UI_RoundRect(t, 5, Fade(COL_ACCENT, 0.17f)); DrawRectangleRoundedLinesEx(t, 0.1f, 4, 1, Fade(COL_ACCENT, 0.6f)); }
        else if (h) UI_RoundRect(t, 5, COL_PANEL2);
        FileIcon(a, (Rectangle){ x + 6, y + 4, tw - 12, th - 28 }, &loaded);
        UI_TextIn(a->name, (Rectangle){ x + 3, y + th - 22, tw - 6, 18 }, 13, selected ? COL_TEXT : (h ? COL_TEXT : (Color){ 200, 196, 189, 255 }), 1);
        if (h)
        {
            hoverIdx = i;
            Tooltip(TextFormat("%s   (%s%s)", a->rel, KindName(a->kind), Placeable(a->kind) ? ": drag it onto the viewport" : ""), (Vector2){ x, y + th + 4 });
        }
    }
    UI_PopClip();

    // clicks: select, double-click opens, press and move drags; right-click: the menu
    if (hoverIdx >= 0 && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
    {
        const Asset *a = &assets[hoverIdx];
        double now = GetTime();
        bool dbl = strcmp(lastClickRel, a->rel) == 0 && now - lastClick < 0.35;
        snprintf(selRel, sizeof(selRel), "%s", a->rel);
        snprintf(lastClickRel, sizeof(lastClickRel), "%s", a->rel);
        lastClick = now;
        if (dbl) { lastClickRel[0] = 0; OpenAsset(a->rel, a->kind); }
        else { pressIdx = hoverIdx; pressPos = m; }
    }
    else if (overArea && hoverIdx < 0 && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) selRel[0] = 0;
    if (hoverIdx >= 0 && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT))
    {
        snprintf(selRel, sizeof(selRel), "%s", assets[hoverIdx].rel);
        ContextMenu(&assets[hoverIdx], m);
    }
    if (pressIdx >= 0 && pressIdx < assetCount && dragIdx < 0 && IsMouseButtonDown(MOUSE_BUTTON_LEFT) && Vector2Distance(m, pressPos) > 6
        && Placeable(assets[pressIdx].kind))
    {
        dragIdx = pressIdx;
        dragAsset = assets[pressIdx];
    }
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) pressIdx = -1;
    if (overArea && !UI_IsTyping() && IsKeyPressed(KEY_BACKSPACE) && curDir[0]) GoUp();
    MenuResults();
}

// --shot mode: show a folder with a file selected
void Assets_Show(const char *dir, const char *selected)
{
    EnterDir(dir);
    snprintf(selRel, sizeof(selRel), "%s", selected);
}

void AssetDrag(void)
{
    if (dragIdx < 0) return;
    Vector2 m = GetMousePosition();
    bool overVp = CheckCollisionPointRec(m, vpRect) && !IsUiDoc();
    const char *label = overVp ? TextFormat("%s  - release to place", dragAsset.name) : dragAsset.name;
    float w = UI_TextWidth(label, 15) + 30;
    UI_RoundRect((Rectangle){ m.x + 12, m.y + 4, w, 24 }, 4, Fade(COL_PANEL2, 0.92f));
    DrawCircle((int)m.x + 23, (int)m.y + 16, 5, KindColor(dragAsset.kind));
    UI_Text(label, m.x + 34, m.y + 8, 15, overVp ? COL_TEXT : COL_DIM);
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT))
    {
        if (CheckCollisionPointRec(m, vpRect))
            ImportFile(Data_Path(dragAsset.rel), ImportParent(), (Vector2){ m.x - vpRect.x, m.y - vpRect.y });
        dragIdx = -1;
    }
}
