#include "ShaderSpec.hpp"

/**
 * @file AsmWeightedRecords.cpp
 * @brief SPIR-V assembly emitter of KernelTemplate::WeightedRecords.
 *
 * One thread makes one vertex record. In a loop over the vertex's terms it sums the position,
 * normal and tangent of source records by their weights, normalises the two directions, takes
 * the tangent's handedness from the first source and writes those ten words.
 */

namespace MayaFlux::Portal::Graphics::detail {

std::string emit_weighted_records(const ShaderSpec& spec)
{
    using Format = Kakshya::GpuDataFormat;
    constexpr std::array<Format, 5> formats {
        Format::FLOAT32, Format::UINT32, Format::UINT32, Format::FLOAT32, Format::FLOAT32
    };

    bool shaped = spec.bindings.size() == formats.size() && spec.pc_fields.size() == 4;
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

    const std::string& source = spec.bindings[0].name;
    const std::string& ranges = spec.bindings[1].name;
    const std::string& sources = spec.bindings[2].name;
    const std::string& weights = spec.bindings[3].name;
    const std::string& vertices = spec.bindings[4].name;

    /** Words of a record the sums cover: position, normal, tangent. */
    constexpr std::array<uint32_t, 9> words { 0, 1, 2, 10, 11, 12, 13, 14, 15 };
    constexpr uint32_t handedness_word = 16;

    std::string text;
    std::set<uint32_t> constants;
    uint32_t next = 0;

    const auto u = [&](uint32_t value) {
        constants.insert(value);
        return "%wr_u" + std::to_string(value);
    };
    const auto ins = [&](std::string_view type, std::string_view opcode, std::initializer_list<std::string> args) {
        std::string id = "%wr" + std::to_string(next++);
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
    const auto load_f32 = [&](const std::string& binding, const std::string& index) {
        return ins("%f32", "OpLoad", { element(binding, index) });
    };
    const auto uadd = [&](const std::string& a, const std::string& b) { return ins("%u32", "OpIAdd", { a, b }); };
    const auto umul = [&](const std::string& a, const std::string& b) { return ins("%u32", "OpIMul", { a, b }); };
    const auto fadd = [&](const std::string& a, const std::string& b) { return ins("%f32", "OpFAdd", { a, b }); };
    const auto fmul = [&](const std::string& a, const std::string& b) { return ins("%f32", "OpFMul", { a, b }); };
    const auto push_constant = [&](uint32_t member) {
        return ins("%u32", "OpLoad", { ins("%ppc_u32", "OpAccessChain", { "%pc", u(member) }) });
    };

    text += "%main = OpFunction %void None %voidfn\n";
    text += "%entry = OpLabel\n";

    const auto v = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%gid_var" }), "0" });
    const auto first = push_constant(0);
    const auto count = push_constant(1);
    const auto stride = push_constant(2);
    const auto source_stride = push_constant(3);

    const auto inside = ins("%bool", "OpULessThan", { v, count });
    text += "OpSelectionMerge %wr_end None\n";
    text += "OpBranchConditional " + inside + " %wr_body %wr_end\n";
    text += "%wr_body = OpLabel\n";

    const auto begin = load_u32(ranges, v);
    const auto end = load_u32(ranges, uadd(v, u(1)));
    text += "OpBranch %wr_pre\n";
    text += "%wr_pre = OpLabel\n";
    text += "OpBranch %wr_head\n";
    text += "%wr_head = OpLabel\n";
    text += "%wr_i = OpPhi %u32 " + begin + " %wr_pre %wr_i_next %wr_next\n";
    std::array<std::string, words.size()> sum;
    for (size_t k = 0; k < words.size(); ++k) {
        sum[k] = "%wr_acc" + std::to_string(k);
        text += sum[k] + " = OpPhi %f32 %wr_zero %wr_pre %wr_sum" + std::to_string(k) + " %wr_next\n";
    }
    const auto more = ins("%bool", "OpULessThan", { "%wr_i", end });
    text += "OpLoopMerge %wr_done %wr_next None\n";
    text += "OpBranchConditional " + more + " %wr_term %wr_done\n";
    text += "%wr_term = OpLabel\n";
    const auto record = umul(load_u32(sources, "%wr_i"), source_stride);
    const auto weight = load_f32(weights, "%wr_i");
    for (size_t k = 0; k < words.size(); ++k) {
        const auto scaled = fmul(weight, load_f32(source, uadd(record, u(words[k]))));
        text += "%wr_sum" + std::to_string(k) + " = OpFAdd %f32 " + sum[k] + " " + scaled + "\n";
    }
    text += "OpBranch %wr_next\n";
    text += "%wr_next = OpLabel\n";
    text += "%wr_i_next = OpIAdd %u32 %wr_i " + u(1) + "\n";
    text += "OpBranch %wr_head\n";
    text += "%wr_done = OpLabel\n";

    const auto normalise = [&](size_t at) {
        const auto squared = fadd(fadd(fmul(sum[at], sum[at]), fmul(sum[at + 1], sum[at + 1])),
            fmul(sum[at + 2], sum[at + 2]));
        const auto positive = ins("%bool", "OpFOrdGreaterThan", { squared, "%wr_zero" });
        const auto inverse = ins("%f32", "OpExtInst", { "%glsl", "InverseSqrt", squared });
        const auto scale = ins("%f32", "OpSelect", { positive, inverse, "%wr_one" });
        for (size_t k = at; k < at + 3; ++k) {
            sum[k] = fmul(sum[k], scale);
        }
    };
    normalise(3);
    normalise(6);

    const auto handedness = load_f32(source,
        uadd(umul(load_u32(sources, begin), source_stride), u(handedness_word)));

    const auto out = umul(uadd(first, v), stride);
    for (size_t k = 0; k < words.size(); ++k) {
        const auto pointer = element(vertices, uadd(out, u(words[k])));
        text += "OpStore " + pointer + " " + sum[k] + "\n";
    }
    const auto pointer = element(vertices, uadd(out, u(handedness_word)));
    text += "OpStore " + pointer + " " + handedness + "\n";

    text += "OpBranch %wr_end\n";
    text += "%wr_end = OpLabel\n";
    text += "OpReturn\n";
    text += "OpFunctionEnd\n";

    std::string declarations;
    for (const uint32_t value : constants) {
        declarations += "%wr_u" + std::to_string(value) + " = OpConstant %u32 " + std::to_string(value) + "\n";
    }
    declarations += "%wr_zero = OpConstant %f32 0.0\n";
    declarations += "%wr_one = OpConstant %f32 1.0\n";
    return declarations + text;
}

} // namespace MayaFlux::Portal::Graphics::detail
