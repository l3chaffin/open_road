// Lit (PBR) vertex shader: world position, normal and tangent for lit.fs
// The renderer also compiles it with INSTANCED defined, for DrawMeshInstanced: each instance's world
// matrix then comes in instanceTransform and mvp is view*projection only.
#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
in vec3 vertexNormal;
in vec4 vertexColor;
in vec4 vertexTangent;          // xyz, w = handedness; (0, 0, 0, 1) on meshes without tangents
#ifdef INSTANCED
in mat4 instanceTransform;
#endif
uniform mat4 mvp;
uniform mat4 matModel;
uniform mat4 matNormal;
out vec3 fragPosition;
out vec2 fragTexCoord;
out vec4 fragColor;
out vec3 fragNormal;
out vec4 fragTangent;

void main()
{
    fragTexCoord = vertexTexCoord;
    fragColor = vertexColor;
#ifdef INSTANCED
    mat3 it = mat3(instanceTransform);
    // the normal matrix: the cofactor matrix (the inverse transpose times the determinant), its sign kept
    mat3 cof = mat3(cross(it[1], it[2]), cross(it[2], it[0]), cross(it[0], it[1]));
    vec4 world = instanceTransform*vec4(vertexPosition, 1.0);
    fragPosition = world.xyz;
    fragNormal = normalize(cof*vertexNormal)*sign(dot(it[0], cof[0]));
    fragTangent = vec4(it*vertexTangent.xyz, vertexTangent.w);
    gl_Position = mvp*world;
#else
    fragPosition = vec3(matModel*vec4(vertexPosition, 1.0));
    fragNormal = normalize(vec3(matNormal*vec4(vertexNormal, 0.0)));
    fragTangent = vec4(vec3(matModel*vec4(vertexTangent.xyz, 0.0)), vertexTangent.w);
    gl_Position = mvp*vec4(vertexPosition, 1.0);
#endif
}
