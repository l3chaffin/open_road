// Shadow map vertex shader (also compiled with INSTANCED defined: see lit.vs)
#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
#ifdef INSTANCED
in mat4 instanceTransform;
#endif
uniform mat4 mvp;
out vec2 fragTexCoord;

void main()
{
    fragTexCoord = vertexTexCoord;
#ifdef INSTANCED
    gl_Position = mvp*(instanceTransform*vec4(vertexPosition, 1.0));
#else
    gl_Position = mvp*vec4(vertexPosition, 1.0);
#endif
}
