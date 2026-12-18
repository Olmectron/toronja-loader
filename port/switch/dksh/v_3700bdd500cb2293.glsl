#version 450
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) in vec4 aPos;
layout(location = 1) in vec4 aQuat;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec4 aTc01;
layout(location = 4) in vec4 aTc2w;
layout(location = 5) in vec4 aView;
layout(location = 6) in vec4 aTc0w;
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec4 vTc01;
layout(location = 2) out vec4 vTc2w;
layout(location = 3) out vec4 vQuat;
layout(location = 4) out vec4 vView;
layout(location = 5) out vec2 vZw;
layout(location = 6) out vec4 vTan;
layout(binding = 0, std140) uniform VS { vec4 f[96]; vec4 uDraw; };
void main() {
    gl_Position = vec4(aPos.x, aPos.y, 2.0 * (aPos.z * uDraw.x + uDraw.y * aPos.w) - aPos.w, aPos.w);
    vZw = aPos.zw; vColor = aColor; vTc01 = aTc01; vTc2w = vec4(aTc2w.xy, aTc0w.x, 0.0); vView = aView;
    vec4 q = aQuat;
    { float d = length(q); q = d > 0.0 ? q * (1.0 / d) : vec4(0.0, 0.0, 0.0, 1.0);
      vQuat = vec4(2.0 * (q.x * q.z + q.w * q.y), 2.0 * (q.y * q.z - q.w * q.x), 1.0 - 2.0 * (q.x * q.x + q.y * q.y), 0.0);
      vTan = vec4(1.0 - 2.0 * (q.y * q.y + q.z * q.z), 2.0 * (q.x * q.y + q.w * q.z), 2.0 * (q.x * q.z - q.w * q.y), 0.0); }
}
