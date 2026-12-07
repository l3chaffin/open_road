// Bloom upsample (Render_ViewEnd): a 3x3 tent filter of the next smaller level, blended with this
// level's downsample by the spread (more spread: the wide levels count more)
#version 330
in vec2 fragTexCoord;
uniform sampler2D texture0;     // the smaller level, already upsampled from below it
uniform sampler2D current;      // this level's downsample
uniform vec2 texel;             // 1/size of texture0
uniform float spread;
out vec4 finalColor;

vec3 S(float x, float y) { return texture(texture0, fragTexCoord + vec2(x, y)*texel).rgb; }

void main()
{
    vec3 up = S(0, 0)*4.0 + (S(-1, 0) + S(1, 0) + S(0, -1) + S(0, 1))*2.0 + S(-1, -1) + S(1, -1) + S(-1, 1) + S(1, 1);
    up /= 16.0;
    finalColor = vec4(mix(texture(current, fragTexCoord).rgb, up, spread), 1.0);
}
