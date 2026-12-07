// The split-sum BRDF table (made once): for n.v (x) and roughness (y), the scale and bias that turn
// F0 into the GGX / Smith / Schlick reflectance integrated over the hemisphere
#version 330
uniform vec2 size;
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

void main()
{
    vec2 p = (gl_FragCoord.xy - 0.5)/(size - 1.0);      // texel centers at 0 and 1
    float ndv = max(p.x, 1e-3), a = p.y*p.y;
    vec3 V = vec3(sqrt(1.0 - ndv*ndv), 0.0, ndv);
    float A = 0.0, B = 0.0, k = a*0.5;
    const uint COUNT = 512u;
    for (uint i = 0u; i < COUNT; i++)
    {
        vec2 xi = vec2(float(i)/float(COUNT), RadicalInverse(i));
        float phi = 2.0*PI*xi.x;
        float cosT = sqrt((1.0 - xi.y)/(1.0 + (a*a - 1.0)*xi.y)), sinT = sqrt(1.0 - cosT*cosT);
        vec3 H = vec3(sinT*cos(phi), sinT*sin(phi), cosT);
        vec3 L = 2.0*dot(V, H)*H - V;
        float ndl = max(L.z, 0.0), ndh = max(H.z, 0.0), vdh = max(dot(V, H), 0.0);
        if (ndl <= 0.0) continue;
        float g = (ndl/(ndl*(1.0 - k) + k))*(ndv/(ndv*(1.0 - k) + k));
        float gv = g*vdh/(ndh*ndv);
        float fc = pow(clamp(1.0 - vdh, 0.0, 1.0), 5.0);
        A += (1.0 - fc)*gv;
        B += fc*gv;
    }
    finalColor = vec4(A/float(COUNT), B/float(COUNT), 0.0, 1.0);
}
