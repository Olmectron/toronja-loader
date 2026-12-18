#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
// out_w, out_h, flip, screen width (lines shown); the image's scale; the pixel and the line the screen starts at in the image
layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; int uX; int uL; };
void main() {
    float fx = vUv.x * float(uP.w) + float(uL), fy = vUv.y * 240.0;  // the screen's pixel, in fractions (a line shows 240 pixels)
    float col = float(uX + 240) - fy;
    float y = uP.z != 0 ? float(uP.y) - fx : fx;
    float row = float(uP.y) - y;
    ivec2 t = clamp(ivec2(vec2(col, row) * float(uS)), ivec2(0), ivec2(uP.x, uP.y) * uS - 1);
    FragColor = vec4(texelFetch(uTex, t, 0).rgb, 1.0);
}
