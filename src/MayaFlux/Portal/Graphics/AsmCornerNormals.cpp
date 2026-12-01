#include "ShaderSpec.hpp"

/**
 * @file AsmCornerNormals.cpp
 * @brief SPIR-V assembly emitter of KernelTemplate::CornerNormals.
 *
 * One thread makes one normal. In a loop over the vertex's corner pairs it sums the cross
 * product of the two edges to the pair's records, normalises the sum, writes it as the
 * record's normal and takes the tangent's part along it away from the tangent, replacing one
 * that lay along the normal with another perpendicular to it. A sum with no direction leaves
 * the normal as it was. Threads read positions and write normals and tangents,
 * which are distinct words.
 */

namespace MayaFlux::Portal::Graphics::detail {

std::string emit_corner_normals(const ShaderSpec& spec)
{
    using Format = Kakshya::GpuDataFormat;
    constexpr std::array<Format, 3> formats { Format::UINT32, Format::UINT32, Format::FLOAT32 };

    bool shaped = spec.bindings.size() == formats.size() && spec.pc_fields.size() == 3;
    for (size_t i = 0; shaped && i < formats.size(); ++i) {
        shaped = spec.bindings[i].format == formats[i];
    }
    for (size_t i = 0; shaped && i < spec.pc_fields.size(); ++i) {
        shaped = spec.pc_fields[i].format == Format::UINT32;
    }
    const uint32_t local = spec.workgroup_size[0];
    if (!shaped || local < 1 || local > 1024) {
        return {};
    }

    const std::string& ranges = spec.bindings[0].name;
    const std::string& ring = spec.bindings[1].name;
    const std::string& vertices = spec.bindings[2].name;

    constexpr uint32_t normal_word = 10;
    constexpr uint32_t tangent_word = 13;

    using Triple = std::array<std::string, 3>;

    std::string text;
    std::set<uint32_t> constants;
    uint32_t next = 0;

    const auto u = [&](uint32_t value) {
        constants.insert(value);
        return "%cn_u" + std::to_string(value);
    };
    const auto ins = [&](std::string_view type, std::string_view opcode, std::initializer_list<std::string> args) {
        std::string id = "%cn" + std::to_string(next++);
        text += id + " = " + std::string(opcode) + " " + std::string(type);
        for (const auto& arg : args) {
            text += " " + arg;
        }
        text += "\n";
        return id;
    };
    const auto element = [&](const std::string& binding, const std::string& index) {
        return ins("%pelem_" + binding, "OpAccessChain", { "%buf_" + binding, "%c0u", index });
    };
    const auto load_u32 = [&](const std::string& binding, const std::string& index) {
        return ins("%u32", "OpLoad", { element(binding, index) });
    };
    const auto uadd = [&](const std::string& a, const std::string& b) { return ins("%u32", "OpIAdd", { a, b }); };
    const auto umul = [&](const std::string& a, const std::string& b) { return ins("%u32", "OpIMul", { a, b }); };
    const auto fadd = [&](const std::string& a, const std::string& b) { return ins("%f32", "OpFAdd", { a, b }); };
    const auto fsub = [&](const std::string& a, const std::string& b) { return ins("%f32", "OpFSub", { a, b }); };
    const auto fmul = [&](const std::string& a, const std::string& b) { return ins("%f32", "OpFMul", { a, b }); };
    const auto push_constant = [&](uint32_t member) {
        return ins("%u32", "OpLoad", { ins("%ppc_u32", "OpAccessChain", { "%pc", u(member) }) });
    };
    const auto load3 = [&](const std::string& at) {
        Triple out;
        for (uint32_t c = 0; c < 3; ++c) {
            out[c] = ins("%f32", "OpLoad", { element(vertices, uadd(at, u(c))) });
        }
        return out;
    };
    const auto store3 = [&](const std::string& at, const Triple& value) {
        for (uint32_t c = 0; c < 3; ++c) {
            const auto pointer = element(vertices, uadd(at, u(c)));
            text += "OpStore " + pointer + " " + value[c] + "\n";
        }
    };
    const auto dot3 = [&](const Triple& a, const Triple& b) {
        return fadd(fadd(fmul(a[0], b[0]), fmul(a[1], b[1])), fmul(a[2], b[2]));
    };
    /** @p value scaled to unit length, or @p otherwise where it has no direction. */
    const auto unit_or = [&](const Triple& value, const Triple& otherwise) {
        const auto squared = dot3(value, value);
        const auto positive = ins("%bool", "OpFOrdGreaterThan", { squared, "%cn_zero" });
        const auto inverse = ins("%f32", "OpExtInst", { "%glsl", "InverseSqrt", squared });
        Triple out;
        for (size_t c = 0; c < 3; ++c) {
            out[c] = ins("%f32", "OpSelect", { positive, fmul(value[c], inverse), otherwise[c] });
        }
        return out;
    };

    text += "%main = OpFunction %void None %voidfn\n";
    text += "%entry = OpLabel\n";

    const auto v = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%gid_var" }), "0" });
    const auto first = push_constant(0);
    const auto count = push_constant(1);
    const auto stride = push_constant(2);

    const auto inside = ins("%bool", "OpULessThan", { v, count });
    text += "OpSelectionMerge %cn_end None\n";
    text += "OpBranchConditional " + inside + " %cn_body %cn_end\n";
    text += "%cn_body = OpLabel\n";

    const auto record = umul(uadd(first, v), stride);
    const auto here = load3(record);
    const auto begin = load_u32(ranges, v);
    const auto end = load_u32(ranges, uadd(v, u(1)));
    text += "OpBranch %cn_pre\n";
    text += "%cn_pre = OpLabel\n";
    text += "OpBranch %cn_head\n";
    text += "%cn_head = OpLabel\n";
    text += "%cn_i = OpPhi %u32 " + begin + " %cn_pre %cn_i_next %cn_next\n";
    Triple sum;
    for (size_t c = 0; c < 3; ++c) {
        sum[c] = "%cn_acc" + std::to_string(c);
        text += sum[c] + " = OpPhi %f32 %cn_zero %cn_pre %cn_sum" + std::to_string(c) + " %cn_next\n";
    }
    const auto more = ins("%bool", "OpULessThan", { "%cn_i", end });
    text += "OpLoopMerge %cn_done %cn_next None\n";
    text += "OpBranchConditional " + more + " %cn_term %cn_done\n";
    text += "%cn_term = OpLabel\n";
    const auto pair = umul("%cn_i", u(2));
    const auto edge = [&](const std::string& at) {
        const auto there = load3(umul(uadd(first, load_u32(ring, at)), stride));
        return Triple { fsub(there[0], here[0]), fsub(there[1], here[1]), fsub(there[2], here[2]) };
    };
    const auto a = edge(pair);
    const auto b = edge(uadd(pair, u(1)));
    for (size_t c = 0; c < 3; ++c) {
        const size_t j = (c + 1) % 3;
        const size_t k = (c + 2) % 3;
        const auto crossed = fsub(fmul(a[j], b[k]), fmul(a[k], b[j]));
        text += "%cn_sum" + std::to_string(c) + " = OpFAdd %f32 " + sum[c] + " " + crossed + "\n";
    }
    text += "OpBranch %cn_next\n";
    text += "%cn_next = OpLabel\n";
    text += "%cn_i_next = OpIAdd %u32 %cn_i " + u(1) + "\n";
    text += "OpBranch %cn_head\n";
    text += "%cn_done = OpLabel\n";

    const auto normal_at = uadd(record, u(normal_word));
    const auto normal = unit_or(sum, load3(normal_at));
    store3(normal_at, normal);

    const auto tangent_at = uadd(record, u(tangent_word));
    const auto tangent = load3(tangent_at);
    const auto along = dot3(normal, tangent);
    const Triple across { fsub(tangent[0], fmul(normal[0], along)), fsub(tangent[1], fmul(normal[1], along)),
        fsub(tangent[2], fmul(normal[2], along)) };
    /** A tangent along the normal leaves nothing to keep, so one is taken across an axis the normal is clear of. */
    const auto upright = ins("%bool", "OpFOrdLessThan", { fmul(normal[1], normal[1]), "%cn_steep" });
    const auto pick = [&](const std::string& first_choice, const std::string& second_choice) {
        return ins("%f32", "OpSelect", { upright, first_choice, second_choice });
    };
    const auto negated = [&](const std::string& value) { return fsub("%cn_zero", value); };
    const Triple spare { pick(negated(normal[2]), "%cn_zero"), pick("%cn_zero", normal[2]),
        pick(normal[0], negated(normal[1])) };
    const Triple fallback = unit_or(spare, tangent);

    const auto enough = ins("%bool", "OpFOrdGreaterThan", { dot3(across, across), "%cn_slight" });
    const Triple kept = unit_or(across, fallback);
    Triple turned;
    for (size_t c = 0; c < 3; ++c) {
        turned[c] = ins("%f32", "OpSelect", { enough, kept[c], fallback[c] });
    }
    store3(tangent_at, turned);

    text += "OpBranch %cn_end\n";
    text += "%cn_end = OpLabel\n";
    text += "OpReturn\n";
    text += "OpFunctionEnd\n";

    std::string declarations;
    for (const uint32_t value : constants) {
        declarations += "%cn_u" + std::to_string(value) + " = OpConstant %u32 " + std::to_string(value) + "\n";
    }
    declarations += "%cn_zero = OpConstant %f32 0.0\n";
    declarations += "%cn_steep = OpConstant %f32 0.81\n";
    declarations += "%cn_slight = OpConstant %f32 1.0e-8\n";
    return declarations + text;
}

} // namespace MayaFlux::Portal::Graphics::detail
