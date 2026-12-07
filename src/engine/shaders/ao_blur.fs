// SSAO blur and upsample (Render_ViewEnd): ssao.fs runs at half size; this pass draws at full size,
// averaging the 4x4 texels around each pixel (one full turn of ssao.fs's 4x4 rotation pattern) and
// weighting each by how close its depth is to the pixel's, so occlusion does not bleed across edges
#version 330
in vec2 fragTexCoord;
uniform sampler2D texture0;     // ssao.fs output (half size)
uniform sampler2D depthTex;     // the view's depth (full size)
uniform vec2 texel;             // one texel of texture0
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
    float sum = 0.0, weightSum = 0.0;
    for (int y = -2; y < 2; y++)
        for (int x = -2; x < 2; x++)
        {
            vec2 uv = fragTexCoord + (vec2(x, y) + 0.5)*texel;
            float zSample = ViewZ(texture(depthTex, uv).r);
            float weight = min(1.0/(1e-3 + abs(z - zSample)/(0.02*z)), 1.0);
            sum += texture(texture0, uv).r*weight;
            weightSum += weight;
        }
    finalColor = vec4(vec3(sum/max(weightSum, 1e-4)), 1.0);
}
