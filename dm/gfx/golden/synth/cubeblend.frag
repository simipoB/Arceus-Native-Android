#version 450
// two cubes blended by a weight, through a face basis and a colour matrix, as Sword / Shield's reflection-cube pass does (gr_frames.c)
layout(binding = 0, std140) uniform C { vec4 p; vec4 basis[4]; vec4 m[4]; } c;
layout(binding = 1) uniform samplerCube a;
layout(binding = 2) uniform samplerCube b;
layout(location = 0) out vec4 o;
void main() {
    vec2 q = gl_FragCoord.xy / c.p.x * 2.0 - 1.0;
    vec3 d = normalize(c.basis[0].xyz * q.x + c.basis[1].xyz * q.y + c.basis[2].xyz);
    vec4 s = mix(textureLod(a, d, c.p.z), textureLod(b, d, c.p.z), c.p.w);
    o = max(vec4(0.0), vec4(dot(c.m[0], s), dot(c.m[1], s), dot(c.m[2], s), dot(c.m[3], s)));
}
