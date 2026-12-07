// raylib's default drawing (the sky backdrop, sun and moon, particles) inside the HDR view. Their
// colors are meant as final screen colors, so they are written as the value the post pass turns back
// into that color (the inverse of the ACES curve).
#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
out vec4 finalColor;

void main()
{
    vec4 c = texture(texture0, fragTexCoord)*colDiffuse*fragColor;
    vec3 y = pow(clamp(c.rgb, 0.0, 1.0), vec3(2.2));
    vec3 a = 2.51 - 2.43*y, b = 0.03 - 0.59*y, k = -0.14*y;
    vec3 x = (-b + sqrt(max(b*b - 4.0*a*k, 0.0)))/(2.0*a);
    finalColor = vec4(x/1.05, c.a);
}
