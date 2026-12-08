// Lit (PBR) fragment shader: glTF metallic-roughness materials. GGX distribution, Smith-Schlick
// visibility, Schlick Fresnel; the sun with cascaded shadows, point and spot lights, the sky as image-based
// light (hemisphere irradiance, prefiltered reflections, split-sum BRDF table), baked light probe volumes
// (spherical harmonics in 3D textures, replacing the hemisphere inside them), baked reflection probes
// (prefiltered octahedral maps in one atlas, replacing the sky's reflection inside their boxes), fog.
// Light colors have pi folded in: a white light on a white Lambert surface facing it gives white.
// Inside the HDR view (outputLinear) it writes linear values; else it tone maps itself (ACES, sRGB).
#version 330
in vec3 fragPosition;
in vec2 fragTexCoord;
in vec4 fragColor;
in vec3 fragNormal;
in vec4 fragTangent;

// Material (every map is bound: missing ones are 1x1 defaults, so nothing branches on "has a texture")
uniform sampler2D texture0;         // base color (sRGB)
uniform vec4 colDiffuse;            // base color factor times the draw's tint
uniform sampler2D metallicMap;      // r (raylib splits glTF's metallic-roughness texture)
uniform sampler2D roughnessMap;     // r
uniform sampler2D normalMap;        // tangent space, linear
uniform sampler2D occlusionMap;     // r
uniform sampler2D emissiveMap;      // sRGB
uniform float metallic;
uniform float roughness;
uniform float specular;             // scales the dielectric reflectance (0.04)
uniform float normalScale;
uniform float occlusionStrength;
uniform vec3 emissive;              // linear
uniform int alphaMode;              // 0 opaque, 1 mask (cut at alphaCutoff), 2 blend (keeps alpha)
uniform float alphaCutoff;
uniform vec2 uvScale;               // the material's texture repeats (UVs times it)
uniform vec2 drawSide;              // x: 1 when both sides are drawn; y: -1 when the transform mirrors

// Scene
uniform vec3 viewPos;
uniform vec3 sunDir;
uniform vec3 sunColor;
uniform vec3 ambSky;
uniform vec3 ambGround;
uniform vec3 fogColor;
uniform float fogDensity;
// The sun's shadow maps share one atlas (shadowMap): map i covers shadowRect[i] (x, y, w, h in 0..1)
// through lightVP[i]. Nearest first, so the first map a point falls in is the sharpest one.
#define MAXC 4
uniform int shadowCount;
uniform mat4 lightVP[MAXC];
uniform vec4 shadowRect[MAXC];
uniform vec2 shadowBias[MAXC];      // x: world units per texel (scales the normal offset), y: depth bias
uniform sampler2DShadow shadowMap;  // compares in hardware: 1 lit, 0 shadowed, blended over the 4 nearest texels
uniform float shadowTexel;          // one atlas texel
uniform sampler2D skySpec;          // the sky's reflection: x = direction height (-1..1), y = roughness
uniform sampler2D brdfLut;          // x = n.v, y = roughness: scale and bias of F0
uniform int isWater;
uniform float time;
uniform int outputLinear;
uniform int physicalFalloff;        // 1: lights fall off with the square of distance, faded out at range
#define MAXL 12
uniform int lightCount;
uniform vec3 lPos[MAXL];
uniform vec3 lCol[MAXL];
uniform vec3 lDir[MAXL];
uniform float lCone[MAXL];
uniform float lRange[MAXL];

// Light probe volumes (probes.c): each texture holds 3 x 3 blocks (x, y) of the probe grid, block k
// the k-th coefficient; probeOrigin is probe (0, 0, 0), probeStep the distance to the next one
#define MAXP 4
uniform int probeCount;
uniform sampler3D probeTex0;
uniform sampler3D probeTex1;
uniform sampler3D probeTex2;
uniform sampler3D probeTex3;
uniform vec3 probeOrigin[MAXP];
uniform vec3 probeStep[MAXP];
uniform vec3 probeDims[MAXP];
uniform float probeScale[MAXP];
uniform float probeBias[MAXP];

// Reflection probes (reflections.c), smallest box first: probe i's cell in reflAtlas starts at pixel
// reflCell[i]; roughness level l sits at reflLevel[l].xy in the cell, an octahedral map (y up) of
// reflLevel[l].z texels across inside a one-texel border. reflParams: x blend distance, y intensity
// times pre-exposure, z 1 for box projection.
#define MAXR 8
#define RLEVELS 6
uniform int reflCount;
uniform sampler2D reflAtlas;
uniform vec3 reflLevel[RLEVELS];
uniform vec2 reflCell[MAXR];
uniform vec3 reflMin[MAXR];
uniform vec3 reflMax[MAXR];
uniform vec3 reflCenter[MAXR];
uniform vec3 reflParams[MAXR];

out vec4 finalColor;

const float PI = 3.14159265;

vec3 toLin(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }

// Map i's coordinates of the point (xy in 0..1 inside the map, z its depth), offset along the normal
// by a few of the map's texels
vec3 ShadowCoord(int i, vec3 N, float ndl)
{
    vec3 p = fragPosition + N*shadowBias[i].x*(1.5 + 3.0*(1.0 - ndl));
    vec4 ls = lightVP[i]*vec4(p, 1.0);
    return ls.xyz/ls.w*0.5 + 0.5;
}

// 3x3 PCF in map i: each lookup is already a bilinear blend of 4 compares, so taps a texel apart
// make a smooth 4-texel-wide filter
float ShadowSample(int i, vec3 c)
{
    vec2 uv = shadowRect[i].xy + c.xy*shadowRect[i].zw;
    float ref = c.z - shadowBias[i].y;
    float sum = 0.0;
    for (int x = -1; x <= 1; x++)
        for (int y = -1; y <= 1; y++)
            sum += texture(shadowMap, vec3(uv + vec2(x, y)*shadowTexel, ref));
    return sum/9.0;
}

// How far inside map i's edges c is, 0 at the margin the filter needs to 1 a band further in
float ShadowInside(int i, vec3 c, float band)
{
    float m = 2.5*shadowTexel/shadowRect[i].z;
    vec2 e = min(c.xy, 1.0 - c.xy) - m;
    if (c.z >= 1.0) return 0.0;
    return clamp(min(e.x, e.y)/band, 0.0, 1.0);
}

float ShadowFactor(vec3 N, float ndl)
{
    for (int i = 0; i < MAXC; i++)
    {
        if (i >= shadowCount) break;
        vec3 c = ShadowCoord(i, N, ndl);
        if (ShadowInside(i, c, 1e-6) <= 0.0) continue;
        float s = ShadowSample(i, c);
        // Near the map's edge, blend into the next map (past the last one, into no shadow)
        float w = ShadowInside(i, c, 0.08);
        if (w < 1.0)
        {
            float next = 1.0;
            if (i + 1 < shadowCount)
            {
                vec3 c2 = ShadowCoord(i + 1, N, ndl);
                if (ShadowInside(i + 1, c2, 1e-6) > 0.0) next = ShadowSample(i + 1, c2);
            }
            s = mix(next, s, w);
        }
        return s;
    }
    return 1.0;
}

// A table's coordinates for p in 0..1, where 0 and 1 are its first and last texels' centers
vec2 Table(sampler2D t, vec2 p) { vec2 n = vec2(textureSize(t, 0)); return (p*(n - 1.0) + 0.5)/n; }

// Volume i's light for a surface at p facing n, and how much the volume covers p (0..1: it fades out
// over the half cell around its outer probes)
vec3 ProbeLight(sampler3D t, int i, vec3 p, vec3 n, out float w)
{
    vec3 dims = probeDims[i];
    vec3 c = (p + n*probeBias[i] - probeOrigin[i])/probeStep[i];
    vec3 e3 = min(c, dims - 1.0 - c);
    w = clamp(min(min(e3.x, e3.y), e3.z) + 0.5, 0.0, 1.0);
    if (w <= 0.0) return vec3(0.0);
    c = clamp(c, vec3(0.0), dims - 1.0);            // texel centers of one block: never blends into the next
    vec3 size = vec3(dims.xy*3.0, dims.z);
    vec3 L[9];
    for (int k = 0; k < 9; k++)
    {
        vec2 block = vec2(float(k - (k/3)*3), float(k/3))*dims.xy;
        L[k] = texture(t, vec3((block + c.xy + 0.5)/size.xy, (c.z + 0.5)/size.z)).rgb;
    }
    vec3 r = L[0] + L[1]*n.y + L[2]*n.z + L[3]*n.x + L[4]*(n.x*n.y) + L[5]*(n.y*n.z)
           + L[6]*(3.0*n.z*n.z - 1.0) + L[7]*(n.x*n.z) + L[8]*(n.x*n.x - n.y*n.y);
    return max(r, vec3(0.0))*probeScale[i];
}

// The probes' light where volumes cover p (blended by coverage), else the sky's hemisphere
vec3 Ambient(vec3 hemi, vec3 p, vec3 n, out float cover)
{
    cover = 0.0;
    if (probeCount <= 0) return hemi;
    vec3 sum = vec3(0.0);
    float w;
    vec3 l;
    l = ProbeLight(probeTex0, 0, p, n, w); sum += l*w; cover += w;
    if (probeCount > 1) { l = ProbeLight(probeTex1, 1, p, n, w); sum += l*w; cover += w; }
    if (probeCount > 2) { l = ProbeLight(probeTex2, 2, p, n, w); sum += l*w; cover += w; }
    if (probeCount > 3) { l = ProbeLight(probeTex3, 3, p, n, w); sum += l*w; cover += w; }
    if (cover <= 0.0) return hemi;
    vec3 probe = sum/cover;
    cover = min(cover, 1.0);
    return mix(hemi, probe, cover);
}

vec2 OctEncode(vec3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 p = n.xz;
    if (n.y < 0.0) p = (1.0 - abs(p.yx))*vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return p;
}

vec3 ReflLevel(int i, int l, vec2 t, vec2 atlasSize)
{
    vec3 lv = reflLevel[l];
    return texture(reflAtlas, (reflCell[i] + lv.xy + 1.0 + t*lv.z)/atlasSize).rgb;
}

// The probes' reflection along R for a surface at p, and how much of it is left to the sky (rest):
// each probe fades in over its blend distance inside its box, the smaller ones in front
vec3 Reflections(vec3 p, vec3 R, float rough, out float rest)
{
    rest = 1.0;
    if (reflCount <= 0) return vec3(0.0);
    vec2 atlasSize = vec2(textureSize(reflAtlas, 0));
    float lev = rough*float(RLEVELS - 1);
    int l0 = int(floor(lev)), l1 = min(l0 + 1, RLEVELS - 1);
    float lf = lev - float(l0);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < MAXR; i++)
    {
        if (i >= reflCount || rest <= 0.001) break;
        vec3 lo = reflMin[i], hi = reflMax[i];
        vec3 e3 = min(p - lo, hi - p);
        float inside = min(min(e3.x, e3.y), e3.z);
        if (inside <= 0.0) continue;
        float w = clamp(inside/max(reflParams[i].x, 1e-3), 0.0, 1.0);
        vec3 d = R;
        if (reflParams[i].z > 0.5)
        {
            vec3 tf = max((hi - p)/R, (lo - p)/R);         // where the ray leaves the box, seen from the capture point
            d = p + R*min(min(tf.x, tf.y), tf.z) - reflCenter[i];
        }
        vec2 t = OctEncode(normalize(d))*0.5 + 0.5;
        vec3 c = mix(ReflLevel(i, l0, t, atlasSize), ReflLevel(i, l1, t, atlasSize), lf);
        sum += c*reflParams[i].y*w*rest;
        rest *= 1.0 - w;
    }
    return sum;
}

vec3 ACES(vec3 x) { return clamp((x*(2.51*x + 0.03))/(x*(2.43*x + 0.59) + 0.14), 0.0, 1.0); }

// Light arriving from L with radiance rad, reflected toward V
vec3 Direct(vec3 N, vec3 V, vec3 L, vec3 rad, vec3 diffColor, vec3 F0, float a)
{
    float ndl = max(dot(N, L), 0.0);
    if (ndl <= 0.0) return vec3(0.0);
    vec3 H = normalize(L + V);
    float ndv = max(dot(N, V), 1e-4), ndh = max(dot(N, H), 0.0), vdh = max(dot(V, H), 0.0);
    float a2 = a*a;
    float d = ndh*ndh*(a2 - 1.0) + 1.0;
    float D = a2/(PI*d*d);
    float k = a*0.5;                                    // Smith-Schlick for analytic lights (k = alpha/2)
    float vis = 0.25/((ndl*(1.0 - k) + k)*(ndv*(1.0 - k) + k));
    vec3 F = F0 + (1.0 - F0)*pow(clamp(1.0 - vdh, 0.0, 1.0), 5.0);
    return ((1.0 - F)*diffColor + D*vis*F*PI)*rad*ndl;
}

void main()
{
    vec2 uv = fragTexCoord*uvScale;
    vec4 base = texture(texture0, uv)*colDiffuse*fragColor;
    if (alphaMode == 1 && base.a < alphaCutoff) discard;
    vec3 albedo = toLin(base.rgb);
    float metal = clamp(metallic*texture(metallicMap, uv).r, 0.0, 1.0);
    float rough = clamp(roughness*texture(roughnessMap, uv).r, 0.045, 1.0);
    float ao = mix(1.0, texture(occlusionMap, uv).r, occlusionStrength);
    vec3 emis = emissive*toLin(texture(emissiveMap, uv).rgb);

    vec3 N = normalize(fragNormal);
    bool backSide = drawSide.x > 0.5 && (gl_FrontFacing == (drawSide.y < 0.0));
    if (backSide) N = -N;
    vec3 T = fragTangent.xyz - N*dot(N, fragTangent.xyz);
    if (dot(T, T) > 1e-8)
    {
        T = normalize(T);
        vec3 B = cross(N, T)*fragTangent.w*drawSide.y;
        vec3 nm = texture(normalMap, uv).xyz*2.0 - 1.0;
        nm.xy *= normalScale;
        N = normalize(T*nm.x + B*nm.y + N*nm.z);
    }
    if (isWater == 1)
    {
        vec2 q = fragPosition.xz;
        N = normalize(vec3(0.05*sin(q.x*0.9 + time*1.3) + 0.03*sin(q.y*1.7 + q.x*0.4 + time*2.1), 1.0,
                           0.05*cos(q.y*0.8 + time*1.1) + 0.03*cos(q.x*1.9 - time*1.7)));
    }
    vec3 V = normalize(viewPos - fragPosition);
    float ndv = max(dot(N, V), 1e-4);
    float a = rough*rough;
    vec3 F0 = mix(vec3(0.04*specular), albedo, metal);
    vec3 diffColor = albedo*(1.0 - metal);

    // The sun and the lights
    vec3 L = -normalize(sunDir);
    float ndl = max(dot(N, L), 0.0);
    float sh = (ndl > 0.0) ? ShadowFactor(N, ndl) : 0.0;
    vec3 col = Direct(N, V, L, sunColor*sh, diffColor, F0, a);
    for (int i = 0; i < MAXL; i++)
    {
        if (i >= lightCount) break;
        vec3 toL = lPos[i] - fragPosition;
        float dist = length(toL);
        vec3 Ld = toL/max(dist, 0.001);
        float att;
        if (physicalFalloff == 1)
        {
            float x = dist/lRange[i], win = clamp(1.0 - x*x*x*x, 0.0, 1.0);
            att = win*win/max(dist*dist, 0.01);
        }
        else
        {
            att = clamp(1.0 - dist/lRange[i], 0.0, 1.0);
            att *= att;
        }
        if (lCone[i] > -1.5) att *= smoothstep(lCone[i], lCone[i] + 0.06, dot(-Ld, lDir[i]));
        col += Direct(N, V, Ld, lCol[i]*att, diffColor, F0, a);
    }

    // The sky: hemisphere irradiance (or the light probes' inside a volume), and prefiltered reflections:
    // the reflection probes' inside their boxes, the rest the sky's (dimmer where the sun is shadowed: a
    // stand-in for the sky being occluded there too; inside a volume also dimmed by how much darker the
    // probes are than the open sky)
    vec3 sky = mix(ambGround, ambSky, N.y*0.5 + 0.5);
    float cover;
    vec3 hemi = Ambient(sky, fragPosition, N, cover);
    vec3 R = reflect(-V, N);
    vec3 pre = texture(skySpec, Table(skySpec, vec2(clamp(R.y, -1.0, 1.0)*0.5 + 0.5, rough))).rgb;
    if (cover > 0.0)
    {
        float lumSky = dot(sky, vec3(0.2126, 0.7152, 0.0722)), lumHemi = dot(hemi, vec3(0.2126, 0.7152, 0.0722));
        pre *= clamp(lumHemi/max(lumSky, 1e-4), 0.0, 1.0);
    }
    float rest;
    vec3 spec = Reflections(fragPosition, R, rough, rest) + pre*rest*(0.45 + 0.55*max(sh, 0.3));
    vec2 ab = texture(brdfLut, Table(brdfLut, vec2(ndv, rough))).rg;
    vec3 Fr = F0 + (max(vec3(1.0 - rough), F0) - F0)*pow(clamp(1.0 - ndv, 0.0, 1.0), 5.0);
    col += diffColor*(1.0 - Fr)*hemi*ao + spec*(F0*ab.x + ab.y)*ao;
    col += emis;

    float fogDist = length(viewPos - fragPosition);
    float f = 1.0 - exp(-pow(fogDist*fogDensity, 2.0));
    col = mix(col, toLin(fogColor), clamp(f, 0.0, 1.0));
    float alpha = alphaMode == 2 ? base.a : 1.0;
    if (outputLinear == 1) { finalColor = vec4(col, alpha); return; }
    finalColor = vec4(pow(ACES(col*1.05), vec3(1.0/2.2)), alpha);
}
