#extension GL_EXT_shader_explicit_arithmetic_types_int32 : require
#extension GL_EXT_scalar_block_layout : require

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

// ---------------------------------------------------------------------------
// Vertex SSBO — matches the 72-byte vertex layout exactly.
// Uses scalar block layout to suppress std430 vec3 padding (16-byte alignment
// would expand the struct, corrupting every field after position).
layout(set = 0, binding = 0, scalar) buffer VertexBuffer {
    float data[];
};

// Offsets within one 72-byte vertex (in float units, stride = 18 words):
//   position  offset  0  (3 floats)
//   color     offset  3  (4 floats)
//   scalar    offset  7  (1 float)
//   uv        offset  8  (2 floats)
//   normal    offset 10  (3 floats)
//   tangent   offset 13  (4 floats)
//   group     offset 17  (1 uint)
const uint STRIDE = 18u;
const uint OFF_POS = 0u;
const uint OFF_COLOR = 3u;
const uint OFF_UV = 8u;

#ifdef UV_FIELD_COLOUR
layout(set = 0, binding = 1) uniform sampler2D tex_sampler;
#endif

// ---------------------------------------------------------------------------
// Push constants — must match UVFieldProcessor::PushConstants (48 bytes)
//   offset  0  vertex_count  uint
//   offset  4  mode          uint   (0 = CARTESIAN, 1 = CYLINDRICAL,
//                                    2 = SPHERICAL,  3 = AXIAL_BLEND)
//   offset  8  write_colour  uint   (0 = UV only, 1 = also write colour)
//   offset 12  _pad          uint
//   offset 16  param_origin  vec3
//   offset 28  param_scale   float
//   offset 32  param_axis    vec3
//   offset 44  param_aux     float  (cylinder height / axial_blend exponent)
// ---------------------------------------------------------------------------
layout(push_constant) uniform PC {
    uint vertex_count;
    uint mode;
    uint write_colour;
    uint _pad;
    vec3 param_origin;
    float param_scale;
    vec3 param_axis;
    float param_aux;
} pc;

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
const float PI = 3.14159265358979323846;
const float TWO_PI = 6.28318530717958647692;
const float EPS = 1e-6;

// ---------------------------------------------------------------------------
// Build an orthonormal frame from a normalised axis n.
// Returns tangent t; bitangent = cross(n, t).
// ---------------------------------------------------------------------------
vec3 make_tangent(vec3 n)
{
    return (abs(n.y) <= abs(n.x) && abs(n.y) <= abs(n.z))
    ? normalize(cross(n, vec3(0.0, 1.0, 0.0))) : normalize(cross(n, vec3(1.0, 0.0, 0.0)));
}

// ---------------------------------------------------------------------------
// Projection functions
// ---------------------------------------------------------------------------

vec2 project_cartesian(vec3 p)
{
    vec3 n = normalize(pc.param_axis);
    vec3 tangent = make_tangent(n);
    vec3 bitangent = cross(n, tangent);
    vec3 d = p - pc.param_origin;
    return vec2(dot(d, tangent), dot(d, bitangent)) * pc.param_scale;
}

vec2 project_cylindrical(vec3 p)
{
    vec3 n = normalize(pc.param_axis);
    vec3 tangent = make_tangent(n);
    vec3 bitangent = cross(n, tangent);
    vec3 d = p - pc.param_origin;
    float axial = dot(d, n);
    float rx = dot(d, tangent);
    float ry = dot(d, bitangent);
    float u = (atan(ry, rx) / PI + 1.0) * 0.5;
    float inv_h = (abs(pc.param_aux) > EPS) ? (1.0 / pc.param_aux) : 1.0;
    float v = axial * inv_h;
    return vec2(u, v);
}

vec2 project_spherical(vec3 p)
{
    vec3 d = p - pc.param_origin;
    float len = length(d);
    if (len < EPS)
        return vec2(0.0);
    vec3 n = d / len;
    float u = (atan(n.z, n.x) / PI + 1.0) * 0.5;
    float v = n.y * 0.5 + 0.5;
    return vec2(u, v);
}

vec2 project_axial_blend(vec3 p)
{
    vec3 d = (p - pc.param_origin) * pc.param_scale;
    vec3 w = pow(abs(d), vec3(pc.param_aux));
    float wsum = w.x + w.y + w.z;
    if (wsum < EPS)
        return vec2(0.0);
    w /= wsum;

    vec2 uv_xz = vec2(d.x, d.z);
    vec2 uv_xy = vec2(d.x, d.y);
    vec2 uv_yz = vec2(d.y, d.z);

    return uv_xz * w.y + uv_xy * w.z + uv_yz * w.x;
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
void main()
{
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= pc.vertex_count)
        return;

    uint base = idx * STRIDE;

    vec3 pos = vec3(data[base + OFF_POS],
            data[base + OFF_POS + 1u],
            data[base + OFF_POS + 2u]);

    vec2 uv;
    switch (pc.mode) {
        case 1:
        uv = project_cylindrical(pos);
        break;
        case 2:
        uv = project_spherical(pos);
        break;
        case 3:
        uv = project_axial_blend(pos);
        break;
        default:
        uv = project_cartesian(pos);
        break;
    }

    data[base + OFF_UV] = uv.x;
    data[base + OFF_UV + 1u] = uv.y;

#ifdef UV_FIELD_COLOUR
    if (pc.write_colour != 0u) {
        vec2 sample_uv = fract(uv);
        vec3 col = texture(tex_sampler, sample_uv).rgb;
        data[base + OFF_COLOR] = col.r;
        data[base + OFF_COLOR + 1u] = col.g;
        data[base + OFF_COLOR + 2u] = col.b;
    }
#endif
}
