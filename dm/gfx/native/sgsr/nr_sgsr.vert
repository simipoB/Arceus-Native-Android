#version 450
// Native renderer (nr_sgsr.c): one triangle over the whole target, feeding Snapdragon Game Super Resolution 1's in_TEXCOORD0 (0..1 over the scaled image)
layout(location = 0) out highp vec4 in_TEXCOORD0;
void main() {
    vec2 c = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    in_TEXCOORD0 = vec4(c, 0.0, 0.0);
    gl_Position = vec4(c * 2.0 - 1.0, 0.0, 1.0);
}
