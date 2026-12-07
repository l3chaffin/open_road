// World: the Terrain, Path, Water and WorldEnvironment components and classes
#include "world_internal.h"

// ----------------------------------------------------------------------------
// Components
// ----------------------------------------------------------------------------
static const char *const luaExt[1] = { ".lua" };

static const PropDesc propsTerrain[] = {
    { "script", "Height Script", PT_FILE, PROP_OFFSET(TerrainData, path), 0, 0, 0, luaExt, 1, 0 },
    { "size", "Size", PT_FLOAT, PROP_OFFSET(TerrainData, size), 1, 10000, 1, NULL, 0, 0 },
    { "resolution", "Resolution", PT_INT, PROP_OFFSET(TerrainData, resolution), 2, 1024, 1, NULL, 0, 0 },
    { "color", "Grass Color", PT_COLOR, PROP_OFFSET(TerrainData, color), 0, 0, 0, NULL, 0, 0 },
    { "cast_shadow", "Cast Shadow", PT_BOOL, PROP_OFFSET(TerrainData, castShadow), 0, 0, 0, NULL, 0, 0 },
};

static void TerrainDefaults(void *data)
{
    TerrainData *d = (TerrainData *)data;
    d->size = 100; d->resolution = 50; d->color = (Color){ 90, 160, 60, 255 }; d->castShadow = true;
}

static int TerrainDataProps(void *data, PropDesc *out, int max)
{
    TerrainData *d = (TerrainData *)data;
    Script_SyncParams(d->path, d->params, &d->paramCount);
    return Script_ParamProps(d->path, d->params, d->paramCount, offsetof(TerrainData, params), out, max);
}

static void TerrainDraw(const Object *o, const void *data, Matrix world)
{
    (void)world;
    const TerrainState *t = World_TerrainOf(o->id);
    if (!t || !t->mesh.vertexCount) return;
    bool shadow = Render_InShadowPass();
    if (shadow && !((const TerrainData *)data)->castShadow) return;
    SetMat(0.05f, 12.0f, 0.0f, (Vector3){ 0 });
    // The terrain is an open surface: where it rises to its edge (the sample's mountain ring), the
    // sun sees it from behind, with no slope beyond to catch the light. Both sides cast.
    if (shadow) Render_SetDoubleSided(true);
    DrawPart(t->mesh, MatrixIdentity(), WHITE);
    if (shadow) Render_SetDoubleSided(false);
}

static void TerrainDescribe(const Object *o, const void *data, char *buf, int size)
{
    const TerrainData *d = (const TerrainData *)data;
    const TerrainState *t = World_TerrainOf(o->id);
    const char *err = d->path[0] ? Script_FileError(d->path) : "";
    if (err[0]) { snprintf(buf, size, "Script error:\n%s", err); return; }
    char range[64] = "";
    if (t && t->h) snprintf(range, sizeof(range), "\nHeights %.1f to %.1f m.", t->hMin, t->hMax);
    if (!d->path[0]) snprintf(buf, size, "Flat: no height script chosen.%s", range);
    else if (!Script_HasFunction(d->path, "height")) snprintf(buf, size, "%s has no height(node, x, z) function.", GetFileName(d->path));
    else snprintf(buf, size, "%d x %d heights from %s%s.%s", d->resolution + 1, d->resolution + 1, GetFileName(d->path),
                  Script_HasFunction(d->path, "ground_color") ? ", colored by its ground_color()" : "", range);
}

const ComponentInfo Engine_TerrainComponent = {
    .name = "Terrain", .desc = "A height field from a Lua file's height(node, x, z) function. Nodes that snap stand on it; paths can flatten it.",
    .size = sizeof(TerrainData), .props = propsTerrain, .propCount = sizeof(propsTerrain)/sizeof(propsTerrain[0]), .addable = false,
    .defaults = TerrainDefaults, .draw = TerrainDraw, .describe = TerrainDescribe, .dataProps = TerrainDataProps, .icon = "terrain",
};

static const PropDesc propsPath[] = {
    { "closed", "Closed Loop", PT_BOOL, PROP_OFFSET(PathData, closed), 0, 0, 0, NULL, 0, 0 },
    { "spacing", "Sample Spacing", PT_FLOAT, PROP_OFFSET(PathData, spacing), 0.25f, 50, 0.05f, NULL, 0, 0 },
    { "follow_terrain", "Follow Terrain", PT_BOOL, PROP_OFFSET(PathData, followTerrain), 0, 0, 0, NULL, 0, 0 },
    { "smoothing", "Smoothing (m)", PT_FLOAT, PROP_OFFSET(PathData, smoothing), 0, 500, 0.5f, NULL, 0, 0 },
    { "min_height", "Min Height", PT_FLOAT, PROP_OFFSET(PathData, minHeight), -1e6f, 1e6f, 0.1f, NULL, 0, 0 },
    { "flatten", "Flatten Terrain", PT_BOOL, PROP_OFFSET(PathData, flatten), 0, 0, 0, NULL, 0, 0 },
    { "falloff", "Flatten Falloff", PT_FLOAT, PROP_OFFSET(PathData, falloff), 0, 500, 0.5f, NULL, 0, 0 },
    { "road", "Road", PT_BOOL, PROP_OFFSET(PathData, road), 0, 0, 0, NULL, 0, 0 },
    { "width", "Road Width", PT_FLOAT, PROP_OFFSET(PathData, width), 0.5f, 100, 0.1f, NULL, 0, 0 },
    { "shoulder", "Shoulder Width", PT_FLOAT, PROP_OFFSET(PathData, shoulder), 0, 20, 0.1f, NULL, 0, 0 },
    { "asphalt", "Asphalt Color", PT_COLOR, PROP_OFFSET(PathData, asphalt), 0, 0, 0, NULL, 0, 0 },
    { "gravel", "Shoulder Color", PT_COLOR, PROP_OFFSET(PathData, gravel), 0, 0, 0, NULL, 0, 0 },
    { "edge_line", "Edge Line Color", PT_COLOR, PROP_OFFSET(PathData, edgeLine), 0, 0, 0, NULL, 0, 0 },
    { "center_line", "Center Line Color", PT_COLOR, PROP_OFFSET(PathData, centerLine), 0, 0, 0, NULL, 0, 0 },
};

static void PathDefaults(void *data)
{
    PathData *d = (PathData *)data;
    d->closed = false; d->spacing = 1.0f; d->followTerrain = true; d->smoothing = 16.0f; d->minHeight = -1000.0f;
    d->flatten = true; d->falloff = 18.5f; d->road = true; d->width = 10.0f; d->shoulder = 1.3f;
    d->asphalt = (Color){ 62, 63, 70, 255 }; d->gravel = (Color){ 120, 112, 100, 255 };
    d->edgeLine = (Color){ 235, 235, 235, 255 }; d->centerLine = (Color){ 245, 190, 30, 255 };
}

static void PathDraw(const Object *o, const void *data, Matrix world)
{
    (void)data; (void)world;
    const PathState *ps = World_PathOf(o->id);
    if (!ps || !ps->mesh.vertexCount || Render_InShadowPass()) return;
    SetMat(0.35f, 40.0f, 0.04f, (Vector3){ 0 });
    DrawPart(ps->mesh, MatrixIdentity(), WHITE);
}

static void PathDescribe(const Object *o, const void *data, char *buf, int size)
{
    (void)data;
    static Vector3 pts[4096];
    int m = World_ControlPoints(o->id, pts, 4096);
    const PathState *ps = World_PathOf(o->id);
    if (m < 2) snprintf(buf, size, "Add two or more child nodes (Node3D): the path runs through them in tree order.");
    else snprintf(buf, size, "%d points, %.0f m long.", m, ps ? ps->length : 0.0f);
}

const ComponentInfo Engine_PathComponent = {
    .name = "Path", .desc = "A smooth curve through the node's children. It can follow and flatten the terrain and draw a road.",
    .size = sizeof(PathData), .props = propsPath, .propCount = sizeof(propsPath)/sizeof(propsPath[0]), .addable = false,
    .defaults = PathDefaults, .draw = PathDraw, .describe = PathDescribe, .icon = "road",
};

static const PropDesc propsWater[] = {
    { "size", "Size", PT_FLOAT, PROP_OFFSET(WaterData, size), 1, 100000, 1, NULL, 0, 0 },
    { "color", "Color", PT_COLOR, PROP_OFFSET(WaterData, color), 0, 0, 0, NULL, 0, 0 },
};
static void WaterDefaults(void *data) { WaterData *d = (WaterData *)data; d->size = 100; d->color = (Color){ 40, 120, 170, 200 }; }

const ComponentInfo Engine_WaterComponent = {
    .name = "Water", .desc = "A flat, transparent water surface at the node's height.",
    .size = sizeof(WaterData), .props = propsWater, .propCount = sizeof(propsWater)/sizeof(propsWater[0]), .addable = false, .defaults = WaterDefaults,
    .usePickBox = true, .pickBox = { { -1, -0.2f, -1 }, { 1, 0.2f, 1 } },
};

static const PropDesc propsEnv[] = {
    { "start_hour", "Start Hour", PT_FLOAT, PROP_OFFSET(EnvironmentData, startHour), 0, 24, 0.1f, NULL, 0, 0 },
    { "day_minutes", "Minutes per Day", PT_FLOAT, PROP_OFFSET(EnvironmentData, dayMinutes), 0.1f, 1440, 0.5f, NULL, 0, 0 },
    { "time_flows", "Time Flows", PT_BOOL, PROP_OFFSET(EnvironmentData, timeFlows), 0, 0, 0, NULL, 0, 0 },
    { "fog_density", "Fog Density", PT_FLOAT, PROP_OFFSET(EnvironmentData, fogDensity), 0, 0.1f, 0.0001f, NULL, 0, 0 },
    { "sun_intensity", "Sun Intensity", PT_FLOAT, PROP_OFFSET(EnvironmentData, sunIntensity), 0, 4, 0.05f, NULL, 0, 0 },
    { "ambient_intensity", "Ambient Intensity", PT_FLOAT, PROP_OFFSET(EnvironmentData, ambientIntensity), 0, 4, 0.05f, NULL, 0, 0 },
    { "physical_units", "Physical Units", PT_BOOL, PROP_OFFSET(EnvironmentData, physicalUnits), 0, 0, 0, NULL, 0, 0 },
    { "exposure_compensation", "Exposure Compensation (EV)", PT_FLOAT, PROP_OFFSET(EnvironmentData, exposureComp), -6, 6, 0.1f, NULL, 0, 0 },
    { "min_ev", "Min EV (night)", PT_FLOAT, PROP_OFFSET(EnvironmentData, minEv), -6, 16, 0.1f, NULL, 0, 0 },
    { "bloom", "Bloom", PT_BOOL, PROP_OFFSET(EnvironmentData, bloom), 0, 0, 0, NULL, 0, 0 },
    { "bloom_intensity", "Bloom Intensity", PT_FLOAT, PROP_OFFSET(EnvironmentData, bloomIntensity), 0, 4, 0.01f, NULL, 0, 0 },
    { "bloom_threshold", "Bloom Threshold", PT_FLOAT, PROP_OFFSET(EnvironmentData, bloomThreshold), 0, 10, 0.05f, NULL, 0, 0 },
    { "bloom_spread", "Bloom Spread", PT_FLOAT, PROP_OFFSET(EnvironmentData, bloomSpread), 0, 1, 0.01f, NULL, 0, 0 },
    { "ssao", "SSAO", PT_BOOL, PROP_OFFSET(EnvironmentData, ssao), 0, 0, 0, NULL, 0, 0 },
    { "ssao_radius", "SSAO Radius", PT_FLOAT, PROP_OFFSET(EnvironmentData, ssaoRadius), 0.05f, 10, 0.05f, NULL, 0, 0 },
    { "ssao_intensity", "SSAO Intensity", PT_FLOAT, PROP_OFFSET(EnvironmentData, ssaoIntensity), 0, 4, 0.05f, NULL, 0, 0 },
    { "ssao_samples", "SSAO Samples", PT_INT, PROP_OFFSET(EnvironmentData, ssaoSamples), 4, 64, 1, NULL, 0, 0 },
    { "ssao_distance", "SSAO Distance", PT_FLOAT, PROP_OFFSET(EnvironmentData, ssaoDistance), 10, 2500, 5, NULL, 0, 0 },
    { "clouds", "Clouds", PT_INT, PROP_OFFSET(EnvironmentData, clouds), 0, 300, 1, NULL, 0, 0 },
    { "cloud_seed", "Cloud Seed", PT_INT, PROP_OFFSET(EnvironmentData, cloudSeed), 0, 1000000, 1, NULL, 0, 0 },
    { "cloud_height", "Cloud Height", PT_FLOAT, PROP_OFFSET(EnvironmentData, cloudHeight), 0, 5000, 1, NULL, 0, 0 },
    { "cloud_spread", "Cloud Spread", PT_FLOAT, PROP_OFFSET(EnvironmentData, cloudSpread), 1, 20000, 1, NULL, 0, 0 },
};

static void EnvDefaults(void *data)
{
    EnvironmentData *d = (EnvironmentData *)data;
    d->startHour = 15; d->dayMinutes = 12; d->timeFlows = true; d->fogDensity = 0.0021f;
    d->sunIntensity = 1; d->ambientIntensity = 1;
    d->physicalUnits = false; d->exposureComp = 0; d->minEv = 2;
    d->bloom = true; d->bloomIntensity = 0.35f; d->bloomThreshold = 1.0f; d->bloomSpread = 0.7f;
    d->ssao = true; d->ssaoRadius = 0.75f; d->ssaoIntensity = 1.2f; d->ssaoSamples = 16; d->ssaoDistance = 200;
    d->clouds = 40; d->cloudSeed = 777; d->cloudHeight = 160; d->cloudSpread = 700;
}

const ComponentInfo Engine_EnvironmentComponent = {
    .name = "Environment", .desc = "Time of day, fog, light levels and clouds for the play session. The first visible one is used. Physical Units: real light levels (lux, candela) with automatic exposure. Bloom and SSAO: post effects of the view.",
    .size = sizeof(EnvironmentData), .props = propsEnv, .propCount = sizeof(propsEnv)/sizeof(propsEnv[0]), .addable = false, .defaults = EnvDefaults, .icon = "sun",
};

static const int terrainComps[] = { COMP_TERRAIN };
const ClassInfo Engine_TerrainClass = {
    .name = "Terrain", .icon = "terrain", .parent = CLS_NODE3D, .components = terrainComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "Ground shaped by a Lua height script. Only its position applies (not rotation or scale)."
};
static const int pathComps[] = { COMP_PATH };
const ClassInfo Engine_PathClass = {
    .name = "Path", .icon = "road", .parent = CLS_NODE3D, .components = pathComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A curve through its child nodes: a road, a track or a route for scripts."
};
static const int envComps[] = { COMP_ENVIRONMENT };
const ClassInfo Engine_EnvironmentClass = {
    .name = "WorldEnvironment", .label = "Environment", .icon = "sun", .parent = CLS_NODE3D, .components = envComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "Time of day, fog and clouds. Clouds circle the node."
};
static const int waterComps[] = { COMP_WATER };
const ClassInfo Engine_WaterClass = {
    .name = "Water", .icon = "shape", .parent = CLS_NODE3D, .components = waterComps, .componentCount = 1,
    .creatable = true, .hasTransform = true,
    .desc = "A flat water surface."
};
