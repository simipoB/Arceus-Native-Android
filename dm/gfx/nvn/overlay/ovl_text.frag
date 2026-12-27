#version 450
// The performance overlay's line (nr_ovl.c ovl_text_draw): a premultiplied RGBA picture of it (GameActivity.java perfBitmap), drawn as is over the quad
layout(push_constant) uniform P { vec4 rect; vec4 color; vec4 shape; vec4 glyph; vec2 target; } p;
layout(binding = 0) uniform sampler2D text;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
void main() { o = texture(text, (uv * 0.5 + 0.5) * p.glyph.xy + p.glyph.zw); }   // (glyph.xy: the part of the texture the picture fills, glyph.zw: where it starts)
