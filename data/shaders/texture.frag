#version 460

#include "include/radiometry_tone.glsl"

layout(location = 0) in vec2 fragTexCoord;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 1) uniform sampler2D texSampler;

void main() {
    vec4 color = texture(texSampler, fragTexCoord);
    outColor = vec4(surface_shown_color(color.rgb), color.a);
}
