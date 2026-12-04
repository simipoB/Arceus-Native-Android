#version 450
// A scaled / mirrored colour copy drawn instead of vkCmdBlitImage, where the destination's format is no blit destination (nr_exec.c copy_draw):
// one triangle over the viewport (the destination rectangle); uv runs over the source rectangle, in texels of the source level (p.src: x0, y0, x1, y1)
layout(location = 0) out vec2 uv;
layout(push_constant) uniform P { vec4 src; vec4 inv; } p;   // inv.xy: 1 / the source level's size, inv.z: the level, inv.w: the layer
void main() {
    vec2 t = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);   // (0,0) (2,0) (0,2)
    gl_Position = vec4(t * 2.0 - 1.0, 0.0, 1.0);
    uv = mix(p.src.xy, p.src.zw, t) * p.inv.xy;
}
