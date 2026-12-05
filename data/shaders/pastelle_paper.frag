#version 460

#include "include/simplex.glsl"
#include "include/radiometry_tone.glsl"

/** As Pastelle::Paper::Constants. Colours are sRGB encoded, mixed as they look. */
layout(push_constant) uniform PaperConstants {
    vec4 base;
    vec4 shade;
    vec4 thread;
    vec4 body;    /**< mottle, warp, veins, detail */
    vec4 strands; /**< fibres, fibre length, fibre width, flecks */
    vec4 rest;    /**< grain, seed */
} paper;

layout(location = 0) out vec4 out_color;

/** Simplex noise turned and moved so that every use of it differs. */
float field(vec2 p, float salt)
{
    vec2 unused;
    const vec2 offset = vec2(mod(salt * 127.1, 289.0), mod(salt * 311.7, 289.0));
    return psrdnoise(p + offset, vec2(0.0), mod(salt * 74.7, 6.2831853), unused);
}

/** Octaves of field(), turned between each so that no axis shows. */
float layered(vec2 p, float salt, int octaves)
{
    const mat2 turn = mat2(0.80, 0.60, -0.60, 0.80);
    float sum = 0.0;
    float reach = 0.0;
    float weight = 0.5;
    for (int i = 0; i < octaves; ++i) {
        sum += weight * field(p, salt + float(i) * 3.7);
        reach += weight;
        p = turn * p * 2.03;
        weight *= 0.55;
    }
    return sum / max(reach, 1e-4);
}

/** Short strands lying along one direction, in patches. */
float strands(vec2 pixel, float angle, float salt)
{
    const float c = cos(angle);
    const float s = sin(angle);
    vec2 p = mat2(c, -s, s, c) * pixel;
    p.y += 6.0 * field(p / 90.0, salt + 1.3);
    const vec2 size = max(paper.strands.yz, vec2(0.5));
    const float line = field(p / size, salt);
    const float patchy = smoothstep(0.05, 0.65, field(pixel / 70.0, salt + 9.1));
    return smoothstep(0.55, 0.85, line) * patchy;
}

void main()
{
    const float seed = paper.rest.y;
    const int octaves = clamp(int(paper.body.w), 1, 8);
    const vec2 pixel = gl_FragCoord.xy;
    const vec2 p = pixel / max(paper.body.x, 1.0);

    const vec2 first = vec2(layered(p, seed, 3), layered(p, seed + 11.0, 3));
    const vec2 bent = p + paper.body.y * first;
    const vec2 second = vec2(layered(bent * 1.7, seed + 23.0, 3), layered(bent * 1.7, seed + 31.0, 3));
    const vec2 q = p + paper.body.y * second;

    const float mottle = layered(q, seed + 41.0, octaves);
    vec3 color = mix(paper.base.rgb, paper.shade.rgb, smoothstep(-0.45, 0.45, mottle));

    const float ridge = 1.0 - abs(layered(q * 2.4, seed + 53.0, 4));
    const float vein = pow(clamp(ridge, 0.0, 1.0), 14.0)
        * smoothstep(-0.3, 0.4, field(p * 1.3, seed + 61.0));
    color = mix(color, paper.thread.rgb, clamp(vein * paper.body.z, 0.0, 1.0));

    if (paper.strands.x > 0.0) {
        const float lean = mod(seed * 12.9, 3.14159265);
        float fibre = strands(pixel, lean, seed + 71.0)
            + strands(pixel, lean + 1.15, seed + 83.0)
            + strands(pixel, lean + 2.30, seed + 97.0);
        color = mix(color, paper.thread.rgb, clamp(fibre * paper.strands.x, 0.0, 1.0));
    }

    if (paper.strands.w > 0.0) {
        const float speck = field(pixel / 3.1, seed + 101.0);
        color = mix(color, paper.thread.rgb, smoothstep(0.72, 0.95, speck) * paper.strands.w);
        color = mix(color, paper.base.rgb * 0.4, smoothstep(0.75, 0.95, -speck) * paper.strands.w);
    }

    color += paper.rest.x * field(pixel * 0.71, seed + 113.0);
    out_color = vec4(surface_shown_color(srgb_to_linear(clamp(color, 0.0, 1.0))), 1.0);
}
