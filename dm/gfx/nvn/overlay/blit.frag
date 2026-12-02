#version 450
// blit.vert's copy: the source level sampled at the destination pixel's centre (nearest or linear, by the sampler the copy chose), its value written as it is
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
layout(set = 0, binding = 0) uniform sampler2DArray s;
layout(push_constant) uniform P { vec4 src; vec4 inv; } p;
void main() { o = textureLod(s, vec3(uv, p.inv.w), p.inv.z); }
