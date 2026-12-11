#ifndef MF_SERIES_PULL_GLSL
#define MF_SERIES_PULL_GLSL

/**
 * The shader side of Buffers::SeriesTable. A series stays where a producer wrote it and
 * the vertices of what draws it read it by address, so the values never reach the host
 * and no pass runs to move them.
 *
 * A vertex of a series is pulled when its tangent.w is -1: tangent.x is the row of the
 * series in the table, tangent.y the point index and tangent.z the corner of what is drawn
 * at the point. A ribbon has corners -1 and +1, the two sides of the line. A square or a bar
 * has corners 0 to 3: bit 0 picks the left or right, bit 1 the bottom or top, which for a bar
 * is its baseline or its value. A vertex of a raster has tangent.w -2 and keeps its own
 * position; its tangent.x is the row, and the fragment shader reads the cells. All of them
 * are small integers, exact as floats, and the mill copies attributes bit for bit.
 */

#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

/** The device address of the table's rows, low word then high. Zero when the batch pulls nothing. */
layout(constant_id = 19) const uint SERIES_ROWS_LOW = 0u;
layout(constant_id = 20) const uint SERIES_ROWS_HIGH = 0u;

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer SeriesFloats {
    float series_float[];
};

layout(buffer_reference, std430, buffer_reference_align = 8) readonly buffer SeriesWords {
    uvec2 series_word[];
};

/**
 * One series or raster, 112 bytes. source is the device address of the first element.
 * encoding 0 is float32, 1 is a double as two uint32 words, low word first.
 * A series reads element i at first + i * stride, and its x is i spread across bounds or,
 * with x_source set, the element x_first + i * x_stride of that source mapped through
 * x_min and x_max. kind 0 draws a line, 2 a square at each point, 3 a bar at each point
 * from the baseline level look.z to the value. A raster (kind 1) is count columns by rows
 * rows and reads column c, row r at first + c * stride + r * row_stride; scale 1 maps the
 * natural logarithm of a raster value, with the range in logarithms. A raster draws the part
 * of its table from x_min to x_max across and look.z to look.w up, as fractions.
 * bounds is x0, y0, x1, y1 in the space of the batch; look.x is half the ribbon width,
 * half the size of a square or half the width of a bar and look.y the aspect ratio.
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
    uint rows;
    uint row_stride;
    uint kind;
    uint scale;
    uvec2 x_source;
    uint x_first;
    uint x_stride;
    uint x_encoding;
    float x_min;
    float x_max;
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

/** One element of a source, narrowed to float. A value that is not finite reads as @p fallback. */
float series_read(uvec2 source, uint encoding, uint element, float fallback)
{
    float raw;
    if (encoding == 1u) {
        raw = series_decode_word_pair(SeriesWords(source).series_word[element]);
    } else {
        raw = SeriesFloats(source).series_float[element];
    }
    return (isnan(raw) || isinf(raw)) ? fallback : raw;
}

float series_element(SeriesRow row, uint element)
{
    return series_read(row.source, row.encoding, element, row.range_min);
}

SeriesRow series_row_of(float row_index)
{
    return SeriesRows(uvec2(SERIES_ROWS_LOW, SERIES_ROWS_HIGH)).series_row[uint(row_index)];
}

/** The level of the value of a point, 0 at the bottom of the range and 1 at the top. */
float series_level(SeriesRow row, uint index)
{
    const float span = row.range_max - row.range_min;
    const float value = series_element(row, row.first + index * row.stride);
    return span != 0.0 ? clamp((value - row.range_min) / span, 0.0, 1.0) : 0.5;
}

/** How far across the bounds a point is, 0 to 1. */
float series_along(SeriesRow row, uint index)
{
    if ((row.x_source.x | row.x_source.y) != 0u) {
        const float span = row.x_max - row.x_min;
        const float x = series_read(row.x_source, row.x_encoding, row.x_first + index * row.x_stride, row.x_min);
        return span != 0.0 ? clamp((x - row.x_min) / span, 0.0, 1.0) : 0.5;
    }
    const uint last = max(row.count, 1u) - 1u;
    return last == 0u ? 0.5 : float(index) / float(last);
}

vec2 series_point(SeriesRow row, uint index)
{
    return vec2(mix(row.bounds.x, row.bounds.z, series_along(row, index)),
        mix(row.bounds.y, row.bounds.w, series_level(row, index)));
}

/** Viridis, the polynomial fit of the map for t in [0, 1], sRGB encoded as the map is defined. */
vec3 series_viridis(float t)
{
    const vec3 c0 = vec3(0.2777273272234177, 0.005407344544966578, 0.3340998053353061);
    const vec3 c1 = vec3(0.1050930431085774, 1.404613529898575, 1.384590162594685);
    const vec3 c2 = vec3(-0.3308618287255563, 0.214847559468213, 0.09509516302823659);
    const vec3 c3 = vec3(-4.634230498983486, -5.799100973351585, -19.33244095627987);
    const vec3 c4 = vec3(6.228269936347081, 14.17993336680509, 56.69055260068105);
    const vec3 c5 = vec3(4.776384997670288, -13.74514537774601, -65.35303263337234);
    const vec3 c6 = vec3(-5.435455855934631, 4.645852612178535, 26.3124352495832);
    return clamp(c0 + t * (c1 + t * (c2 + t * (c3 + t * (c4 + t * (c5 + t * c6))))), 0.0, 1.0);
}

/**
 * The colour of a raster fragment. The tag is the vertex tag with tangent.x the row of
 * the raster in the table and tangent.w -2, and uv runs 0 to 1 across the quad with
 * v 0 at the bottom, so row 0 is the bottom row. The value of the cell the fragment
 * falls in is mapped through the range to viridis.
 */
vec3 series_raster_color(vec4 tag, vec2 uv)
{
    const SeriesRow row = series_row_of(tag.x);
    const vec2 at = clamp(mix(vec2(row.x_min, row.look.z), vec2(row.x_max, row.look.w), clamp(uv, 0.0, 1.0)), 0.0, 1.0);
    const uint column = min(uint(at.x * float(row.count)), row.count - 1u);
    const uint line = min(uint(at.y * float(row.rows)), row.rows - 1u);
    float value = series_element(row, row.first + column * row.stride + line * row.row_stride);
    if (row.scale == 1u) {
        value = log(max(value, 1.0e-30));
    }
    const float span = row.range_max - row.range_min;
    return series_viridis(span != 0.0 ? clamp((value - row.range_min) / span, 0.0, 1.0) : 0.5);
}

/**
 * The position of a pulled vertex. A line is the point moved half the ribbon width along
 * the normal of the series there, on the side the vertex names, the tangent taken from the
 * neighbours so a ribbon is as thick at any slope. A square is the point moved to one of its
 * corners. A bar is a column from the baseline to the value at the point.
 */
vec3 series_vertex_position(vec4 tag)
{
    const SeriesRow row = series_row_of(tag.x);
    const uint last = max(row.count, 1u) - 1u;
    const uint index = min(uint(tag.y), last);
    const float aspect = row.look.y;
    const vec2 here = series_point(row, index);

    if (row.kind == 2u) {
        const uint corner = uint(tag.z);
        const vec2 offset = vec2(float(corner & 1u) * 2.0 - 1.0, float((corner >> 1u) & 1u) * 2.0 - 1.0);
        return vec3(here + vec2(offset.x / aspect, offset.y) * row.look.x, 0.0);
    }

    if (row.kind == 3u) {
        const uint corner = uint(tag.z);
        const float baseline = mix(row.bounds.y, row.bounds.w, row.look.z);
        const float side = float(corner & 1u) * 2.0 - 1.0;
        return vec3(here.x + side * row.look.x / aspect, mix(baseline, here.y, float((corner >> 1u) & 1u)), 0.0);
    }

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
