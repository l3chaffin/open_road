# Materials, batching and the road to PBR — design for review

Status: **accepted 2026-12-06** (recommendations 1-3). Phases A-D done. Light units: the engine's scale by default (pi folded into light colors); the Environment's Physical Units toggle switches to lux / candela with automatic exposure. Phase C kept the window's MSAA for the UI, so the 3D view is multisampled in the HDR target and the 2D UI on the window.
Conventions: OpenGL throughout (counter-clockwise front faces, culled back faces, right-handed, column vectors).

## Goals

- glTF 2.0 metallic-roughness materials: base color, metallic-roughness, normal, occlusion and emissive
  textures plus their factors, `doubleSided`, and `alphaMode` (OPAQUE / MASK / BLEND).
- Untextured content (Shapes, build scripts, terrain, roads, vertex-colored models) keeps today's look
  and today's performance.
- Static geometry stays batched (one draw call per chunk and per material, not one per node).
- CPU geometry for picking, bounds and colliders keeps working unchanged.
- Use raylib's own pieces where they exist: `LoadModel` materials, `Material`/`MaterialMap`, `Texture2D`,
  `LoadShader`, and rlgl framebuffers.

## Where things stand (what PBR collides with)

| Area | Today | Problem for PBR |
|---|---|---|
| Vertex data (`MeshBuilder`) | position, normal, UV (always 0), color: 36 bytes | no UVs, no tangents, no material |
| Model import (`resource.c`) | all meshes flattened into one builder; the albedo texture is **sampled into vertex colors** | texture detail lost; no other maps; one material per file |
| Batching (`scene_draw.c`) | static geometry merged per chunk (12×12 grid), cast / no-cast, drawn with one `SetMat(0.12, 20, 0)` | a merged chunk can only have one material |
| Material knobs | `SetMat(spec, shine, refl, emissive)` uniforms, set per draw | Blinn-Phong values, not PBR |
| Shader (`render.c`) | inline strings; linear lighting, ACES and gamma **inside every draw** | no HDR buffer; raylib-shader draws (particles, sun) bypass tone mapping |
| Render targets | `Render_ShadowEnd` calls `EndTextureMode()`, which always rebinds the screen | the main pass cannot render into an offscreen (HDR) target |

## Decisions (recommended)

### 1. Materials are resources with ids

A material registry beside the model cache, `MaterialRes` in a new `material.c`:

```c
typedef struct MaterialRes {
    char name[OBJ_NAME];        // "robot.glb#Metal", or a .mat file path later
    Color baseColor;            // factor (sRGB), multiplied by the texture and vertex color
    float metallic, roughness;  // factors 0..1
    Vector3 emissive;           // factor (linear)
    float normalScale, occlusionStrength, alphaCutoff;
    int alphaMode;              // MAT_OPAQUE, MAT_MASK, MAT_BLEND
    bool doubleSided;
    Texture2D baseTex, metallicTex, roughnessTex, normalTex, occlusionTex, emissiveTex;   // id 0: none (a 1x1 default is bound)
} MaterialRes;
int Mat_Find(const char *name);  const MaterialRes *Mat_Get(int id);
```

- **Material 0 is the default material**: white base color times the vertex color, roughness and metallic chosen
  to match today's `SetMat(0.12, 20, 0)` look, no textures. Every existing builder produces material 0, so
  Shapes, build scripts, terrain and roads look exactly as they do now.
- glTF materials come from raylib's `LoadModel` (`model.materials[i].maps[MATERIAL_MAP_ALBEDO / METALNESS /
  NORMAL / ROUGHNESS / OCCLUSION / EMISSION]`). The importer **takes ownership of the textures** (copies the
  `Texture2D`s, zeroes them in the model before `UnloadModel`), so they stay on the GPU. Factors and flags raylib
  does not expose (`alphaMode`, `doubleSided`, `normalScale`) are read with cgltf, which raylib already
  compiles in and exports. raylib splits glTF's combined metallic-roughness texture into two textures
  (`MATERIAL_MAP_METALNESS`, `MATERIAL_MAP_ROUGHNESS`), so materials keep two maps.
- `.mat` files (done 2026-12-08): text files the editor creates and edits in the Inspector, assigned to Shapes (box-projected UVs, a meter a repeat) and as a Model's override; a packed ORM map is split by channel; tiling is a shader uniform. Build scripts do not take them yet.

### 2. MeshBuilder carries UVs, tangents and a material per triangle

- Per vertex: position, normal, **UV**, **tangent (xyz + handedness w)**, color → 52 bytes (was 36).
- Per triangle: a `unsigned short` material id, CPU-only (not uploaded).
- `MB_SetMaterial(b, id)` sets the material for the triangles added after it (like rlgl's state), default 0.
  **No existing call site changes.** New `MB_VertexEx` / `MB_TriEx` take UVs and tangents.
- `MB_Append` / `MB_AppendBuilder` copy UVs and tangents; tangents are transformed by the matrix's 3×3 part
  and their handedness flips under a mirroring transform (the same `Mat_Mirrors` check the winding fix uses).
- Tangents: from the glTF file when present (raylib loads `mesh.tangents`); otherwise generated at import per
  vertex from UVs (accumulated per triangle, Gram-Schmidt). MikkTSpace only if normal maps show seams.
- Memory cost: about +45% CPU memory per vertex on geometry kept for picking. Acceptable at current scene sizes
  (the largest sample prefab is ~7k triangles); revisit if scenes reach millions of triangles.

### 3. Batching: chunk × material buckets

- Opaque and MASK triangles are batched per **(chunk, cast shadow, material)**. Each bucket is one GPU mesh and
  one draw call with its material's textures bound. A typical chunk uses 1–5 materials, so draw calls grow from
  ~288 worst case to a few hundred — fine for GL 3.3.
- Moving (dynamic) objects get one GPU mesh per material, the same way.
- **BLEND materials are not batched**: drawn per node after the opaque scene, sorted back to front, in the same
  phase as water and particles.
- **Double-sided materials**: their buckets draw inside `Render_SetDoubleSided(true)` (done in the culling work).
- Skinned models (Animator): one draw per material submesh of the node.
- Glow parts stay as they are for now; later they become emissive material instances.

### 4. One PBR shader, no branches on "has texture"

- Every material binds all five maps; missing maps bind 1×1 defaults (white base, white metallic-roughness,
  flat normal (0.5, 0.5, 1), white occlusion, black emissive), so the shader always multiplies and never branches.
- `SetMat(spec, shine, refl, emissive)` stays for one transition period as a shim that maps to roughness /
  metallic / emissive (roughness ≈ sqrt(2 / (shine + 2))), so water, clouds and glow parts keep working until moved
  to materials.
- Shaders move to files under the engine's data (`shaders/lit.vs`, `lit.fs`) loaded with raylib's `LoadShader`,
  hot-reloaded like scripts. (Phase D.)

### 5. Color pipeline

- Base color and emissive textures are sRGB; metallic-roughness, normal and occlusion are linear. rlgl has no sRGB
  texture formats, so the shader decodes sRGB maps after sampling (small filtering error, standard for GL 3.3 engines).
- Lighting is accumulated in linear HDR into an offscreen float target; **one post pass** applies exposure, ACES and
  the sRGB encode. ACES and `pow(1/2.2)` leave the lit shader.
- Things drawn with raylib's default shader (particles, sun and moon spheres, editor 3D overlays) are drawn into the
  HDR target in linear values (particles get a small shader of their own), or after the post pass (editor overlays).
- MSAA moves from the window to the HDR target (multisampled renderbuffer, resolved before the post pass).

## Phases

| Phase | Work | Visible change |
|---|---|---|
| **A** (#4) | Render-target nesting: the shadow pass restores whatever target was bound before it | none |
| **B** (#1) | MeshBuilder UVs / tangents / material ids; material registry; importer keeps textures; chunk × material buckets; today's shader samples the base color texture | textured models show real texture detail instead of baked vertex colors |
| **C** (#3) | HDR target, post pass (exposure + ACES + sRGB), MSAA on the target, particles in linear | none intended (same tone curve); bright areas stop clipping per draw |
| **D** | PBR shader (GGX, Smith, Schlick), image-based lighting from the procedural sky (irradiance, prefiltered specular, BRDF LUT), light units, shader files | the PBR look |

Each phase ends with all tests passing and something to check by playing. Before C: record frame times of a heavy
view, and add small reference-image render tests (growing `cull_test`'s center-pixel check).

## Open questions for you

1. **Material per triangle + `MB_SetMaterial`** (recommended, no call-site churn) vs. a list of submeshes per builder?
2. **BLEND materials drawn per node, unbatched and sorted** — acceptable? (Glass, foliage cards with soft edges.)
3. **`.mat` files** for user-made materials: in this round (Phase B) or after PBR works?
4. **Light units** (Phase D) change what `intensity` means. Convert existing scenes automatically when loading, or
   keep the old scale with a fixed conversion factor?

## Decisions taken (review of 2026-12-06)

1. Material per triangle with `MB_SetMaterial` — accepted.
2. BLEND materials drawn per node, unbatched, sorted — accepted. **Phase B scope:** alpha is still ignored as today
   (vertex alpha is forced opaque); BLEND and MASK handling arrive with the PBR shader in phase D. Phase B does
   honor `doubleSided`, because culling is now on.
3. `.mat` files — after PBR works.
4. Light units — open; decided in phase D with a recommendation.
