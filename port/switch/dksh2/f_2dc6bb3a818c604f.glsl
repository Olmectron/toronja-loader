#version 450
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uDepth;
void main() {
    // (from 2^23 up a float is a whole number already, and adding 0.5 would round it up to the next even one: 0xffffff to 0x1000000,
    // whose three bytes are 0, the far plane read as the near one)
    float f = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r * 16777215.0;
    uint d = f < 8388608.0 ? uint(f + 0.5) : min(uint(f), 16777215u);
    FragColor = vec4(0.0, float((d >> 16) & 255u), float((d >> 8) & 255u), float(d & 255u)) / 255.0;
}
