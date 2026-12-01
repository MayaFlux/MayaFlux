#include "ShaderSpec.hpp"

/**
 * @file AsmDisplacedRecords.cpp
 * @brief SPIR-V assembly emitter of KernelTemplate::DisplacedRecords.
 *
 * One thread moves one vertex. In a loop over the records of the vertex's ring it sums their
 * source normals, normalises the sum and writes the source position of the vertex, moved along
 * that direction by the vertex's height, as the position of its record. A sum with no direction
 * leaves the position as the source has it. Only positions are written, so the source may be
 * the written buffer.
 */

namespace MayaFlux::Portal::Graphics::detail {

std::string emit_displaced_records(const ShaderSpec& spec)
{
    using Format = Kakshya::GpuDataFormat;
    constexpr std::array<Format, 5> formats {
        Format::FLOAT32, Format::UINT32, Format::UINT32, Format::FLOAT32, Format::FLOAT32
    };

    bool shaped = spec.bindings.size() == formats.size() && spec.pc_fields.size() == 5;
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
    const std::string& ring = spec.bindings[2].name;
    const std::string& heights = spec.bindings[3].name;
    const std::string& vertices = spec.bindings[4].name;

    constexpr uint32_t normal_word = 10;

    using Triple = std::array<std::string, 3>;

    std::string text;
    std::set<uint32_t> constants;
    uint32_t next = 0;

    const auto u = [&](uint32_t value) {
        constants.insert(value);
        return "%dr_u" + std::to_string(value);
    };
    const auto ins = [&](std::string_view type, std::string_view opcode, std::initializer_list<std::string> args) {
        std::string id = "%dr" + std::to_string(next++);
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
    const auto source_first = push_constant(3);
    const auto source_stride = push_constant(4);

    const auto inside = ins("%bool", "OpULessThan", { v, count });
    text += "OpSelectionMerge %dr_end None\n";
    text += "OpBranchConditional " + inside + " %dr_body %dr_end\n";
    text += "%dr_body = OpLabel\n";

    const auto begin = load_u32(ranges, v);
    const auto end = load_u32(ranges, uadd(v, u(1)));
    text += "OpBranch %dr_pre\n";
    text += "%dr_pre = OpLabel\n";
    text += "OpBranch %dr_head\n";
    text += "%dr_head = OpLabel\n";
    text += "%dr_i = OpPhi %u32 " + begin + " %dr_pre %dr_i_next %dr_next\n";
    Triple sum;
    for (size_t c = 0; c < 3; ++c) {
        sum[c] = "%dr_acc" + std::to_string(c);
        text += sum[c] + " = OpPhi %f32 %dr_zero %dr_pre %dr_sum" + std::to_string(c) + " %dr_next\n";
    }
    const auto more = ins("%bool", "OpULessThan", { "%dr_i", end });
    text += "OpLoopMerge %dr_done %dr_next None\n";
    text += "OpBranchConditional " + more + " %dr_term %dr_done\n";
    text += "%dr_term = OpLabel\n";
    const auto member = umul(uadd(source_first, load_u32(ring, "%dr_i")), source_stride);
    for (uint32_t c = 0; c < 3; ++c) {
        const auto read = load_f32(source, uadd(member, u(normal_word + c)));
        text += "%dr_sum" + std::to_string(c) + " = OpFAdd %f32 " + sum[c] + " " + read + "\n";
    }
    text += "OpBranch %dr_next\n";
    text += "%dr_next = OpLabel\n";
    text += "%dr_i_next = OpIAdd %u32 %dr_i " + u(1) + "\n";
    text += "OpBranch %dr_head\n";
    text += "%dr_done = OpLabel\n";

    const auto squared = fadd(fadd(fmul(sum[0], sum[0]), fmul(sum[1], sum[1])), fmul(sum[2], sum[2]));
    const auto positive = ins("%bool", "OpFOrdGreaterThan", { squared, "%dr_zero" });
    const auto inverse = ins("%f32", "OpExtInst", { "%glsl", "InverseSqrt", squared });
    const auto scale = ins("%f32", "OpSelect", { positive, inverse, "%dr_zero" });
    const auto reach = fmul(scale, load_f32(heights, v));

    const auto from = umul(uadd(source_first, v), source_stride);
    Triple moved;
    for (uint32_t c = 0; c < 3; ++c) {
        moved[c] = fadd(load_f32(source, uadd(from, u(c))), fmul(sum[c], reach));
    }
    const auto out = umul(uadd(first, v), stride);
    for (uint32_t c = 0; c < 3; ++c) {
        const auto pointer = element(vertices, uadd(out, u(c)));
        text += "OpStore " + pointer + " " + moved[c] + "\n";
    }

    text += "OpBranch %dr_end\n";
    text += "%dr_end = OpLabel\n";
    text += "OpReturn\n";
    text += "OpFunctionEnd\n";

    std::string declarations;
    for (const uint32_t value : constants) {
        declarations += "%dr_u" + std::to_string(value) + " = OpConstant %u32 " + std::to_string(value) + "\n";
    }
    declarations += "%dr_zero = OpConstant %f32 0.0\n";
    return declarations + text;
}

} // namespace MayaFlux::Portal::Graphics::detail
