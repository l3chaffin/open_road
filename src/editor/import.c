// Editor: importing files dropped on the window or dragged from the Assets dock (models, sounds, scenes, prefabs, UI layouts)
#include "editor.h"

// A dropped sound file (copied into the data folder's sounds folder if it is outside the data
// folder) becomes a group node with an AudioSource on the ground under viewport point `at`
static bool ImportSound(const char *path, int parent, Vector2 at)
{
    char rel[OBJ_NAME + 64];
    if (!Data_RelativePath(path, rel, sizeof(rel)))
    {
        snprintf(rel, sizeof(rel), "sounds/%s", GetFileName(path));
        if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the file name is too long (at most %d characters).", GetFileName(path), OBJ_NAME - 8); return false; }
        char dst[DATA_PATH_MAX];
        snprintf(dst, sizeof(dst), "%s", Data_Path(rel));
        if (FileExists(dst)) Log(LOG_INFO_C, "%s already exists - using it (replace that file to change the sound).", dst);
        else
        {
            int size = 0;
            unsigned char *bytes = LoadFileData(path, &size);
            MakeDirectory(Data_Path("sounds"));
            bool ok = bytes && SaveFileData(dst, bytes, size);
            UnloadFileData(bytes);
            if (!ok) { Log(LOG_ERR_C, "Could not copy %s to %s.", GetFileName(path), dst); return false; }
            Log(LOG_OK_C, "Imported %s", dst);
        }
    }
    if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the path is too long (at most %d characters inside %s).", rel, OBJ_NAME - 1, Data_Dir()); return false; }
    int id = CreateObjectAt(CLS_NODE3D, parent, at, NULL);
    if (id < 0) return false;
    Object *o = Scene_Get(id);
    AudioData *ad = (AudioData *)Obj_AddComp(o, COMP_AUDIO);
    if (ad) snprintf(ad->path, OBJ_NAME, "%s", rel);
    snprintf(o->name, OBJ_NAME, "%s", GetFileNameWithoutExt(rel));
    Scene_UniqueName(id);
    URefreshLast(id);               // one undo step with the creation
    TrackReset();
    if (!Audio_SoundLoaded(rel) && Audio_Ready()) Log(LOG_ERR_C, "%s could not be read as a sound.", rel);
    return true;
}

// The node new files go under: the selection, or its parent if it is not a 3D node
int ImportParent(void)
{
    Object *s = Scene_Get(sel);
    return s && s->cls != CLS_NODE3D ? s->parent : sel;
}

// One file (absolute, or relative to the current folder): scenes and UI layouts open in a tab; models,
// sounds and prefabs are placed on the ground under viewport point `at`. Model and sound files from
// outside the data folder are copied into its models (or sounds) folder first. True if a node was made.
bool ImportFile(const char *path, int parent, Vector2 at)
{
    const char *ext = GetFileExtension(path);
    if (ext && SameNoCase(ext, ".scene", -1))
    {
        char rel[OBJ_NAME + 64];
        if (!Data_RelativePath(path, rel, sizeof(rel)) || strlen(rel) >= OBJ_NAME)
            Log(LOG_WARN_C, "%s: scenes must be inside %s.", GetFileName(path), Data_Dir());
        else OpenDoc(rel, DOC_SCENE);
        return false;
    }
    if (ext && SameNoCase(ext, Ui_Extensions[0], -1))
    {
        char rel[OBJ_NAME + 64];
        if (!Data_RelativePath(path, rel, sizeof(rel)) || strlen(rel) >= OBJ_NAME)
            Log(LOG_WARN_C, "%s: UI layouts must be inside %s.", GetFileName(path), Data_Dir());
        else OpenDoc(rel, DOC_UI);
        return false;
    }
    if (IsUiDoc()) { Log(LOG_WARN_C, "%s: switch to a scene tab to add files to a scene.", GetFileName(path)); return false; }
    if (ext && SameNoCase(ext, Prefab_Extensions[0], -1))
    {
        char rel[OBJ_NAME + 64];
        if (playing) { Log(LOG_WARN_C, "Stop playing before placing prefabs."); return false; }
        if (!Data_RelativePath(path, rel, sizeof(rel)) || strlen(rel) >= OBJ_NAME)
        {
            Log(LOG_WARN_C, "%s: prefabs must be inside %s (save them with Save as Prefab, or copy them into %s/prefabs).", GetFileName(path), Data_Dir(), Data_Dir());
            return false;
        }
        return InstantiateAt(rel, parent, at) >= 0;
    }
    bool sound = false;
    for (int k = 0; k < 4; k++) if (ext && SameNoCase(ext, Audio_Extensions[k], -1)) sound = true;
    if (sound)
    {
        if (playing) { Log(LOG_WARN_C, "Stop playing before importing sounds."); return false; }
        return ImportSound(path, parent, at);
    }
    bool known = false;
    for (int k = 0; k < 3; k++) if (ext && SameNoCase(ext, Res_ModelExtensions[k], -1)) known = true;
    if (!known) { Log(LOG_WARN_C, "%s: not a model, sound, prefab or scene file (use .glb, .gltf, .obj, .wav, .ogg, .mp3, .flac, .prefab or .scene).", GetFileName(path)); return false; }
    if (playing) { Log(LOG_WARN_C, "Stop playing before importing models."); return false; }
    char rel[OBJ_NAME + 64];
    if (!Data_RelativePath(path, rel, sizeof(rel)))
    {
        if (SameNoCase(ext, ".gltf", -1))
        {
            Log(LOG_WARN_C, "%s: a .gltf file uses separate .bin and texture files. Copy them all into %s/models, then drop the .gltf from there (or export a .glb).", GetFileName(path), Data_Dir());
            return false;
        }
        snprintf(rel, sizeof(rel), "models/%s", GetFileName(path));
        char dst[DATA_PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/%s", Data_Dir(), rel);
        if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the file name is too long (at most %d characters).", GetFileName(path), OBJ_NAME - 8); return false; }
        if (FileExists(dst)) Log(LOG_INFO_C, "%s already exists - using it (edit or replace that file to update the model).", dst);
        else
        {
            int size = 0;
            unsigned char *bytes = LoadFileData(path, &size);
            MakeDirectory(Data_Path("models"));
            bool ok = bytes && SaveFileData(dst, bytes, size);
            UnloadFileData(bytes);
            if (!ok) { Log(LOG_ERR_C, "Could not copy %s to %s.", GetFileName(path), dst); return false; }
            Log(LOG_OK_C, "Imported %s", dst);
        }
    }
    if (strlen(rel) >= OBJ_NAME) { Log(LOG_WARN_C, "%s: the path is too long (at most %d characters inside %s).", rel, OBJ_NAME - 1, Data_Dir()); return false; }
    bool made = CreateObjectAt(CLS_MODEL, parent, at, rel) >= 0;
    const ModelRes *r = Res_Model(rel);
    if (!r->ok) Log(LOG_ERR_C, "%s could not be read - the node shows a placeholder box.", rel);
    return made;
}

// Files dropped on the window, placed under the mouse (side by side), or the viewport's middle
void ImportDroppedFiles(void)
{
    if (!IsFileDropped() || ProjectsDialogOpen()) return;     // the Projects dialog opens a dropped folder
    FilePathList files = LoadDroppedFiles();
    Vector2 m = GetMousePosition();
    bool overView = CheckCollisionPointRec(m, vpRect) && !playing;
    Vector2 at = overView ? (Vector2){ m.x - vpRect.x, m.y - vpRect.y } : (Vector2){ vpRect.width*0.5f, vpRect.height*0.5f };
    int parent = ImportParent();
    int made = 0;
    for (unsigned int i = 0; i < files.count; i++)
        if (ImportFile(files.paths[i], parent, (Vector2){ at.x + made*30.0f, at.y })) made++;
    UnloadDroppedFiles(files);
}
