// Bloom downsample (Render_ViewEnd): 13 taps in five overlapping boxes, halving the size. The first
// level exposes the HDR image, keeps what is above the threshold (soft knee) and weights each box by
// 1/(1 + brightness) so single bright pixels do not flicker.
#version 330
in vec2 fragTexCoord;
uniform sampler2D texture0;
uniform vec2 texel;             // 1/size of the source
uniform int firstLevel;
uniform float exposure;
uniform float threshold;
out vec4 finalColor;

vec3 S(float x, float y) { return texture(texture0, fragTexCoord + vec2(x, y)*texel).rgb; }
float Luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

vec3 Prefilter(vec3 c)
{
    c *= exposure;
    float br = max(c.r, max(c.g, c.b));
    float knee = threshold*0.5 + 1e-4;
    float soft = clamp(br - threshold + knee, 0.0, 2.0*knee);
    soft = soft*soft/(4.0*knee);
    return c*max(soft, br - threshold)/max(br, 1e-4);
}

void main()
{
    vec3 a = S(-2, 2), b = S(0, 2), c = S(2, 2);
    vec3 d = S(-2, 0), e = S(0, 0), f = S(2, 0);
    vec3 g = S(-2, -2), h = S(0, -2), i = S(2, -2);
    vec3 j = S(-1, 1), k = S(1, 1), l = S(-1, -1), m = S(1, -1);
    if (firstLevel == 1)
    {
        vec3 g0 = Prefilter((j + k + l + m)*0.25);
        vec3 g1 = Prefilter((a + b + d + e)*0.25), g2 = Prefilter((b + c + e + f)*0.25);
        vec3 g3 = Prefilter((d + e + g + h)*0.25), g4 = Prefilter((e + f + h + i)*0.25);
        float w0 = 0.5/(1.0 + Luma(g0)), w1 = 0.125/(1.0 + Luma(g1)), w2 = 0.125/(1.0 + Luma(g2));
        float w3 = 0.125/(1.0 + Luma(g3)), w4 = 0.125/(1.0 + Luma(g4));
        finalColor = vec4((g0*w0 + g1*w1 + g2*w2 + g3*w3 + g4*w4)/(w0 + w1 + w2 + w3 + w4), 1.0);
        return;
    }
    vec3 o = e*0.125 + (a + c + g + i)*0.03125 + (b + d + f + h)*0.0625 + (j + k + l + m)*0.125;
    finalColor = vec4(o, 1.0);
}
