#version 460

#include "include/radiometry_tone.glsl"

layout(location = 0) in vec3 fragColor;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = vec4(surface_shown_color(fragColor), 1.0);
}
