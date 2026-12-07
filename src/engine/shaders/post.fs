// The HDR view's post pass (Render_ViewEnd): exposure, the ACES curve and the sRGB encode
#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform float exposure;
out vec4 finalColor;

vec3 ACES(vec3 x) { return clamp((x*(2.51*x + 0.03))/(x*(2.43*x + 0.59) + 0.14), 0.0, 1.0); }

void main()
{
    vec3 c = ACES(texture(texture0, fragTexCoord).rgb*exposure*1.05);
    finalColor = vec4(pow(c, vec3(1.0/2.2)), 1.0);
}
