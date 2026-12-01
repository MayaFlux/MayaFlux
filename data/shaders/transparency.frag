#version 460

/**
 * Lays the transparent surfaces of a destination over what is behind them: the
 * weighted mean of their colours, as opaque as they cover together.
 */

layout(set = 0, binding = 1) uniform sampler2D accumulated;
layout(set = 0, binding = 2) uniform sampler2D coverage;

layout(location = 0) out vec4 out_color;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    float covered = texelFetch(coverage, at, 0).r;
    if (covered <= 0.0) {
        discard;
    }
    vec4 sum = texelFetch(accumulated, at, 0);
    out_color = vec4(sum.rgb / max(sum.a, 1e-5), covered);
}
