// The procedural sky's prefiltered reflection (remade when the sky changes): the sky only varies with
// height, so one row per roughness (y) of the GGX-blurred sky for each reflection height (x, -1..1)
// is the whole environment map. The sky's colors are screen colors: as radiance they are the values
// the post pass turns back into them, so a mirror shows the sky as it is drawn.
#version 330
uniform vec2 size;
uniform vec3 skyTop;
uniform vec3 skyHorizon;
out vec4 finalColor;

const float PI = 3.14159265;

float RadicalInverse(uint b)
{
    b = (b << 16u) | (b >> 16u);
    b = ((b & 0x55555555u) << 1u) | ((b & 0xAAAAAAAAu) >> 1u);
    b = ((b & 0x33333333u) << 2u) | ((b & 0xCCCCCCCCu) >> 2u);
    b = ((b & 0x0F0F0F0Fu) << 4u) | ((b & 0xF0F0F0F0u) >> 4u);
    b = ((b & 0x00FF00FFu) << 8u) | ((b & 0xFF00FF00u) >> 8u);
    return float(b)*2.3283064365386963e-10;
}

vec3 Sky(vec3 d)
{
    vec3 s = mix(skyHorizon, skyTop, pow(clamp(d.y, 0.0, 1.0), 0.6));
    if (d.y < 0.0) s = mix(skyHorizon, skyHorizon*0.35, clamp(-d.y*3.0, 0.0, 1.0));
    vec3 y = pow(clamp(s, 0.0, 0.995), vec3(2.2));
    vec3 a = 2.51 - 2.43*y, b = 0.03 - 0.59*y, k = -0.14*y;
    return (-b + sqrt(max(b*b - 4.0*a*k, 0.0)))/(2.0*a)/1.05;
}

void main()
{
    vec2 p = (gl_FragCoord.xy - 0.5)/(size - 1.0);      // texel centers at 0 and 1
    float h = p.x*2.0 - 1.0, a = p.y*p.y;
    vec3 N = vec3(sqrt(max(1.0 - h*h, 0.0)), h, 0.0);
    vec3 up = abs(N.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 tx = normalize(cross(up, N)), ty = cross(N, tx);
    vec3 sum = vec3(0.0);
    float w = 0.0;
    const uint COUNT = 256u;
    for (uint i = 0u; i < COUNT; i++)
    {
        vec2 xi = vec2(float(i)/float(COUNT), RadicalInverse(i));
        float phi = 2.0*PI*xi.x;
        float cosT = sqrt((1.0 - xi.y)/(1.0 + (a*a - 1.0)*xi.y)), sinT = sqrt(1.0 - cosT*cosT);
        vec3 H = tx*(sinT*cos(phi)) + ty*(sinT*sin(phi)) + N*cosT;
        vec3 L = 2.0*dot(N, H)*H - N;
        float ndl = dot(N, L);
        if (ndl <= 0.0) continue;
        sum += Sky(L)*ndl;
        w += ndl;
    }
    finalColor = vec4(sum/max(w, 1e-4), 1.0);
}
