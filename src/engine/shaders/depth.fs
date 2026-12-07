// Shadow map fragment shader: only depth, except that cut-out (mask) materials cut their holes
#version 330
in vec2 fragTexCoord;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform int alphaMode;
uniform float alphaCutoff;
out vec4 finalColor;

void main()
{
    if (alphaMode == 1 && texture(texture0, fragTexCoord).a*colDiffuse.a < alphaCutoff) discard;
    finalColor = vec4(1.0);
}
