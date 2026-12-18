#version 450
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec4 aPrimary;
layout(location = 3) in vec4 aSecondary;
layout(location = 4) in vec4 aUv01;
layout(location = 5) in vec2 aUv2;
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec4 vPrimary;
layout(location = 2) out vec4 vSecondary;
layout(location = 3) out vec4 vUv01;
layout(location = 4) out vec2 vUv2;
void main() {
    gl_Position = vec4(aPos, 1.0);
    vColor = aColor; vPrimary = aPrimary; vSecondary = aSecondary; vUv01 = aUv01; vUv2 = aUv2;
}
