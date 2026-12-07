// SSAO (Render_ViewEnd): normal-oriented hemisphere ambient occlusion from the view's depth, drawn at
// half the view's size (ao_blur.fs brings it back to full size).
// Normals are rebuilt from neighboring depths (the side with the smaller step, so edges do not smear);
// the samples spread over a hemisphere around the normal, rotated per pixel in a 4x4 pattern that
// ao_blur.fs averages away. Writes the ambient light left: 1 open, 0 fully occluded.
#version 330
in vec2 fragTexCoord;
uniform sampler2D texture0;     // the view's depth
uniform vec2 texel;             // one texel of the view's depth (full size)
uniform vec2 tanHalf;           // tan(fovy/2)*aspect, tan(fovy/2)
uniform vec2 nearFar;
uniform float radius;           // world units
uniform float intensity;
uniform int samples;
uniform float fadeDistance;
out vec4 finalColor;

float ViewZ(float d)
{
    float n = nearFar.x, f = nearFar.y;
    return 2.0*n*f/(f + n - (d*2.0 - 1.0)*(f - n));
}

vec3 ViewPos(vec2 uv)
{
    float z = ViewZ(texture(texture0, uv).r);
    return vec3((uv*2.0 - 1.0)*tanHalf*z, -z);
}

void main()
{
    // This pass runs at half size: a pixel's center falls between four depth texels. Use the center of
    // one of them, so the neighbors read below for the normal really are the next texels.
    vec2 uv = (floor(fragTexCoord/texel) + 0.5)*texel;
    float d = texture(texture0, uv).r;
    if (d >= 1.0) { finalColor = vec4(1.0); return; }      // sky
    vec3 p = ViewPos(uv);
    float dist = -p.z;
    float fade = 1.0 - smoothstep(fadeDistance*0.6, fadeDistance, dist);
    if (fade <= 0.0) { finalColor = vec4(1.0); return; }

    vec3 l = ViewPos(uv - vec2(texel.x, 0.0)), r = ViewPos(uv + vec2(texel.x, 0.0));
    vec3 b = ViewPos(uv - vec2(0.0, texel.y)), t = ViewPos(uv + vec2(0.0, texel.y));
    vec3 dx = abs(r.z - p.z) < abs(p.z - l.z) ? r - p : p - l;
    vec3 dy = abs(t.z - p.z) < abs(p.z - b.z) ? t - p : p - b;
    vec3 n = normalize(cross(dx, dy));

    // per-pixel rotation from a 4x4 interleaved pattern
    ivec2 px = ivec2(gl_FragCoord.xy) & 3;
    float a = (float(px.x + px.y*4) + 0.5)/16.0*6.2831853;
    vec3 rv = vec3(cos(a), sin(a), 0.0);
    vec3 tg = rv - n*dot(rv, n);
    if (dot(tg, tg) < 1e-4) tg = cross(n, vec3(0.0, 1.0, 0.0));
    tg = normalize(tg);
    mat3 tbn = mat3(tg, cross(n, tg), n);

    float bias = 0.02*radius + 0.0004*dist;
    float occ = 0.0;
    int count = clamp(samples, 1, 64);
    for (int i = 0; i < count; i++)
    {
        // cosine-weighted directions on a spiral; lengths crowd toward the center
        float u = (float(i) + 0.5)/float(count);
        float phi = float(i)*2.3999632;
        float sr = sqrt(u);
        vec3 h = vec3(cos(phi)*sr, sin(phi)*sr, sqrt(1.0 - u));
        float s = fract(float(i)*0.618034 + 0.31);
        h *= mix(0.1, 1.0, s*s);
        vec3 sp = p + tbn*h*radius;
        if (sp.z >= -nearFar.x) continue;
        vec2 suv = sp.xy/(-sp.z)/tanHalf*0.5 + 0.5;
        if (any(lessThan(suv, vec2(0.0))) || any(greaterThan(suv, vec2(1.0)))) continue;
        float sz = ViewPos(suv).z;
        float range = smoothstep(0.0, 1.0, radius/max(abs(p.z - sz), 1e-4));
        occ += (sz >= sp.z + bias ? 1.0 : 0.0)*range;
    }
    float ao = pow(clamp(1.0 - occ/float(count), 0.0, 1.0), intensity);
    finalColor = vec4(vec3(mix(1.0, ao, fade)), 1.0);
}
