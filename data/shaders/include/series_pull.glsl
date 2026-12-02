#ifndef MF_SERIES_PULL_GLSL
#define MF_SERIES_PULL_GLSL

/**
 * The shader side of Portal::Forma::Plot::SeriesTable. A series stays where a
 * producer wrote it and the vertices of a ribbon read it by address, so the
 * values never reach the host and no pass runs to move them.
 *
 * A vertex is pulled when its tangent.w is negative: tangent.x is the row of
 * the series in the table, tangent.y the point index and tangent.z the side
 * of the ribbon, -1 or +1. All three are small integers, exact as floats, and
 * the mill copies attributes bit for bit.
 */

#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

/** The device address of the table's rows, low word then high. Zero when the batch pulls nothing. */
layout(constant_id = 15) const uint SERIES_ROWS_LOW = 0u;
layout(constant_id = 16) const uint SERIES_ROWS_HIGH = 0u;

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer SeriesFloats {
    float series_float[];
};

layout(buffer_reference, std430, buffer_reference_align = 8) readonly buffer SeriesWords {
    uvec2 series_word[];
};

/**
 * One series, 64 bytes. source is the device address of the first element.
 * encoding 0 is float32, 1 is a double as two uint32 words, low word first.
 * Element i is read at offset + i * stride. bounds is x0, y0, x1, y1 in the
 * space of the batch; look is half the ribbon width and the aspect ratio.
 */
struct SeriesRow {
    uvec2 source;
    uint count;
    uint stride;
    uint first;
    uint encoding;
    float range_min;
    float range_max;
    vec4 bounds;
    vec4 look;
};

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer SeriesRows {
    SeriesRow series_row[];
};

bool series_pulls()
{
    return (SERIES_ROWS_LOW | SERIES_ROWS_HIGH) != 0u;
}

float series_decode_word_pair(uvec2 word)
{
    const uint high = word.y;
    const uint low = word.x;
    const uint sign_bit = high & 0x80000000u;
    const uint biased = (high >> 20) & 0x7FFu;

    if (biased == 0u) {
        return 0.0;
    }
    if (biased == 0x7FFu) {
        const bool payload = (high & 0xFFFFFu) != 0u || low != 0u;
        return uintBitsToFloat(payload ? 0x7FC00000u : (sign_bit | 0x7F800000u));
    }

    const int exponent = int(biased) - 1023 + 127;
    if (exponent <= 0) {
        return 0.0;
    }
    if (exponent >= 255) {
        return uintBitsToFloat(sign_bit | 0x7F800000u);
    }

    const uint mantissa = ((high & 0xFFFFFu) << 3) | (low >> 29);
    return uintBitsToFloat(sign_bit | (uint(exponent) << 23) | mantissa);
}

float series_value(SeriesRow row, uint index)
{
    const uint element = row.first + index * row.stride;
    float raw;
    if (row.encoding == 1u) {
        raw = series_decode_word_pair(SeriesWords(row.source).series_word[element]);
    } else {
        raw = SeriesFloats(row.source).series_float[element];
    }
    return (isnan(raw) || isinf(raw)) ? row.range_min : raw;
}

vec2 series_point(SeriesRow row, uint index)
{
    const uint last = max(row.count, 1u) - 1u;
    const float along = last == 0u ? 0.5 : float(index) / float(last);
    const float span = row.range_max - row.range_min;
    const float level = span != 0.0
        ? clamp((series_value(row, index) - row.range_min) / span, 0.0, 1.0)
        : 0.5;
    return vec2(mix(row.bounds.x, row.bounds.z, along), mix(row.bounds.y, row.bounds.w, level));
}

/**
 * The position of a pulled vertex: the point's position moved half the ribbon
 * width along the normal of the series there, on the side the vertex names.
 * The tangent comes from the neighbours, so a ribbon is as thick at any slope.
 */
vec3 series_vertex_position(vec4 tag)
{
    const SeriesRow row = SeriesRows(uvec2(SERIES_ROWS_LOW, SERIES_ROWS_HIGH)).series_row[uint(tag.x)];
    const uint last = max(row.count, 1u) - 1u;
    const uint index = min(uint(tag.y), last);
    const float aspect = row.look.y;

    const vec2 here = series_point(row, index);
    const vec2 before = series_point(row, index > 0u ? index - 1u : 0u);
    const vec2 after = series_point(row, index < last ? index + 1u : last);

    vec2 direction = vec2((after.x - before.x) * aspect, after.y - before.y);
    const float size = length(direction);
    direction = size > 0.0 ? direction / size : vec2(1.0, 0.0);
    const vec2 normal = vec2(-direction.y, direction.x);
    const vec2 edge = vec2(normal.x / aspect, normal.y) * row.look.x * tag.z;
    return vec3(here + edge, 0.0);
}

#endif
