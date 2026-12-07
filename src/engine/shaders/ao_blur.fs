// SSAO blur (Render_ViewEnd): averages the 4x4 rotation pattern of ssao.fs, weighting each texel by
// how close its depth is to the center's, so occlusion does not bleed across edges
#version 330
in vec2 fragTexCoord;
uniform sampler2D texture0;     // ssao.fs output
uniform sampler2D depthTex;
uniform vec2 texel;
uniform vec2 nearFar;
out vec4 finalColor;

float ViewZ(float d)
{
    float n = nearFar.x, f = nearFar.y;
    return 2.0*n*f/(f + n - (d*2.0 - 1.0)*(f - n));
}

void main()
{
    float z = ViewZ(texture(depthTex, fragTexCoord).r);
    float sum = 0.0, wsum = 0.0;
    for (int y = -2; y < 2; y++)
        for (int x = -2; x < 2; x++)
        {
            vec2 uv = fragTexCoord + (vec2(x, y) + 0.5)*texel;
            float zs = ViewZ(texture(depthTex, uv).r);
            float w = 1.0/(1e-3 + abs(z - zs)/(0.02*z));
            w = min(w, 1.0);
            sum += texture(texture0, uv).r*w;
            wsum += w;
        }
    finalColor = vec4(vec3(sum/max(wsum, 1e-4)), 1.0);
}
