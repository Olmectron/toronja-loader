#version 450
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform usampler2D uStencil;
void main() { FragColor = vec4(float(texelFetch(uStencil, ivec2(gl_FragCoord.xy), 0).r) / 255.0, 0.0, 0.0, 0.0); }
