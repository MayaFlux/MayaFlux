#include "FragmentRewrite.hpp"

#include <spirv_cross/spirv.hpp>

namespace MayaFlux::Portal::Graphics {

namespace {

    constexpr size_t k_header_words = 5;
    constexpr size_t k_bound_word = 3;
    constexpr size_t k_version_word = 1;
    constexpr uint32_t k_version_1_4 = 0x00010400;
    constexpr float k_weight_scale = 3000.0F;
    constexpr float k_weight_floor = 0.01F;

    using Words = std::vector<uint32_t>;

    /** Append one instruction. */
    void emit(Words& to, spv::Op op, std::initializer_list<uint32_t> operands)
    {
        to.push_back(static_cast<uint32_t>((operands.size() + 1) << spv::WordCountShift) | static_cast<uint32_t>(op));
        to.insert(to.end(), operands);
    }

    void emit(Words& to, spv::Op op, std::span<const uint32_t> operands)
    {
        to.push_back(static_cast<uint32_t>((operands.size() + 1) << spv::WordCountShift) | static_cast<uint32_t>(op));
        to.insert(to.end(), operands.begin(), operands.end());
    }

    struct Instruction {
        spv::Op op;
        std::span<const uint32_t> operands;
        size_t offset;
    };

    std::optional<std::vector<Instruction>> parse(std::span<const uint32_t> code)
    {
        if (code.size() < k_header_words || code[0] != spv::MagicNumber) {
            return std::nullopt;
        }

        std::vector<Instruction> instructions;
        for (size_t at = k_header_words; at < code.size();) {
            const uint32_t count = code[at] >> spv::WordCountShift;
            if (count == 0 || at + count > code.size()) {
                return std::nullopt;
            }
            instructions.push_back({ static_cast<spv::Op>(code[at] & spv::OpCodeMask), code.subspan(at + 1, count - 1), at });
            at += count;
        }
        return instructions;
    }

    /** The literal string starting at the first of the given words, and the words it takes. */
    std::pair<std::string, size_t> literal_string(std::span<const uint32_t> words)
    {
        std::string text;
        for (size_t index = 0; index < words.size(); ++index) {
            for (uint32_t byte = 0; byte < 4; ++byte) {
                const auto value = static_cast<char>((words[index] >> (8 * byte)) & 0xFFU);
                if (value == '\0') {
                    return { text, index + 1 };
                }
                text.push_back(value);
            }
        }
        return { text, words.size() };
    }

    bool declares_global(spv::Op op)
    {
        return (op >= spv::OpTypeVoid && op <= spv::OpTypeForwardPointer)
            || (op >= spv::OpConstantTrue && op <= spv::OpSpecConstantOp)
            || op == spv::OpVariable || op == spv::OpUndef;
    }

    /** Declarations added to a module, reusing the types it already has. */
    class Declarations {
    public:
        Declarations(const std::vector<Instruction>& instructions, uint32_t bound)
            : m_instructions(instructions)
            , m_next(bound)
        {
        }

        uint32_t id() { return m_next++; }

        [[nodiscard]] uint32_t bound() const { return m_next; }

        [[nodiscard]] const Words& words() const { return m_words; }

        /** A type, which a module may declare only once. */
        uint32_t type(spv::Op op, std::initializer_list<uint32_t> operands)
        {
            for (const auto& held : m_instructions) {
                if (held.op == op && held.operands.size() == operands.size() + 1
                    && std::equal(operands.begin(), operands.end(), held.operands.begin() + 1)) {
                    return held.operands[0];
                }
            }
            for (const auto& [held_op, held_operands, result] : m_added) {
                if (held_op == op && std::ranges::equal(held_operands, operands)) {
                    return result;
                }
            }
            const uint32_t result = id();
            Words line { result };
            line.insert(line.end(), operands);
            emit(m_words, op, std::span<const uint32_t> { line });
            m_added.push_back({ op, Words(operands), result });
            return result;
        }

        uint32_t constant(uint32_t of, uint32_t value)
        {
            const uint32_t result = id();
            emit(m_words, spv::OpConstant, { of, result, value });
            return result;
        }

        uint32_t variable(uint32_t pointer, spv::StorageClass storage)
        {
            const uint32_t result = id();
            emit(m_words, spv::OpVariable, { pointer, result, static_cast<uint32_t>(storage) });
            return result;
        }

    private:
        struct Added {
            spv::Op op;
            Words operands;
            uint32_t result;
        };

        const std::vector<Instruction>& m_instructions;
        std::vector<Added> m_added;
        Words m_words;
        uint32_t m_next;
    };

    struct Module {
        uint32_t entry {};
        std::vector<uint32_t> interface;
        std::optional<uint32_t> color;
        std::optional<uint32_t> frag_coord;
        bool second_output {};
        std::set<uint32_t> bound_in_set_zero;
    };

    /** @param lists_all Whether an entry point names every global it uses, as it does from SPIR-V 1.4 on. */
    std::optional<Module> inspect(const std::vector<Instruction>& instructions, std::string_view entry_point, bool lists_all)
    {
        Module module;
        std::unordered_map<uint32_t, uint32_t> locations;
        std::unordered_map<uint32_t, uint32_t> sets;
        std::unordered_map<uint32_t, uint32_t> bindings;
        std::unordered_set<uint32_t> outputs;
        size_t entry_points = 0;

        for (const auto& held : instructions) {
            entry_points += held.op == spv::OpEntryPoint ? 1 : 0;
            const auto operands = held.operands;
            if (held.op == spv::OpEntryPoint && operands.size() >= 3
                && operands[0] == static_cast<uint32_t>(spv::ExecutionModelFragment)) {
                const auto [name, words] = literal_string(operands.subspan(2));
                if (name == entry_point) {
                    module.entry = operands[1];
                    const auto rest = operands.subspan(2 + words);
                    module.interface.assign(rest.begin(), rest.end());
                }
            } else if (held.op == spv::OpDecorate && operands.size() >= 3) {
                switch (static_cast<spv::Decoration>(operands[1])) {
                case spv::DecorationLocation:
                    locations[operands[0]] = operands[2];
                    break;
                case spv::DecorationDescriptorSet:
                    sets[operands[0]] = operands[2];
                    break;
                case spv::DecorationBinding:
                    bindings[operands[0]] = operands[2];
                    break;
                case spv::DecorationBuiltIn:
                    if (operands[2] == static_cast<uint32_t>(spv::BuiltInFragCoord)) {
                        module.frag_coord = operands[0];
                    }
                    break;
                default:
                    break;
                }
            } else if (held.op == spv::OpVariable && operands.size() >= 3
                && operands[2] == static_cast<uint32_t>(spv::StorageClassOutput)) {
                outputs.insert(operands[1]);
            }
        }

        if (module.entry == 0) {
            return std::nullopt;
        }

        const auto is_mine = [&](uint32_t variable) { return entry_points < 2 || std::ranges::contains(module.interface, variable); };
        const auto is_others = [&](const auto& held) { return !is_mine(held.first); };
        std::erase_if(locations, is_others);
        if (lists_all) {
            std::erase_if(bindings, is_others);
        }

        for (const auto& [variable, binding] : bindings) {
            const auto set = sets.find(variable);
            if (set == sets.end() || set->second == 0) {
                module.bound_in_set_zero.insert(binding);
            }
        }

        for (const uint32_t variable : outputs) {
            const auto location = locations.find(variable);
            if (location == locations.end()) {
                continue;
            }
            if (location->second == 0) {
                module.color = variable;
            } else if (location->second == 1) {
                module.second_output = true;
            }
        }
        return module;
    }

    /** Whether a variable points at a vec4 of 32 bit floats. */
    bool is_float4(const std::vector<Instruction>& instructions, uint32_t variable)
    {
        const auto declaration = [&instructions](spv::Op op, uint32_t result, size_t at) -> const Instruction* {
            const auto found = std::ranges::find_if(instructions, [&](const Instruction& held) {
                return held.op == op && held.operands.size() > at && held.operands[at] == result;
            });
            return found == instructions.end() ? nullptr : &*found;
        };

        const auto* held = declaration(spv::OpVariable, variable, 1);
        const auto* pointer = held ? declaration(spv::OpTypePointer, held->operands[0], 0) : nullptr;
        const auto* vector = pointer ? declaration(spv::OpTypeVector, pointer->operands[2], 0) : nullptr;
        if (!vector || vector->operands[2] != 4) {
            return false;
        }
        const auto* scalar = declaration(spv::OpTypeFloat, vector->operands[1], 0);
        return scalar && scalar->operands[1] == 32;
    }

}

std::optional<std::vector<uint32_t>> rewrite_fragment(
    std::span<const uint32_t> code,
    std::string_view entry_point,
    FragmentPass pass,
    uint32_t depth_binding)
{
    const auto instructions = parse(code);
    if (!instructions) {
        return std::nullopt;
    }
    const auto module = inspect(*instructions, entry_point, code[k_version_word] >= k_version_1_4);
    if (!module) {
        return std::nullopt;
    }

    const bool by_depth = pass == FragmentPass::Behind || pass == FragmentPass::Front
        || pass == FragmentPass::Beyond;
    if (by_depth) {
        if (module->bound_in_set_zero.contains(depth_binding)) {
            return std::nullopt;
        }
    } else if (!module->color || !is_float4(*instructions, *module->color)
        || (pass == FragmentPass::Accumulate && module->second_output)) {
        return std::nullopt;
    }

    Declarations declared(*instructions, code[k_bound_word]);
    Words annotations;
    std::vector<uint32_t> interface = module->interface;

    const uint32_t void_type = declared.type(spv::OpTypeVoid, {});
    const uint32_t function_type = declared.type(spv::OpTypeFunction, { void_type });
    const uint32_t bool_type = declared.type(spv::OpTypeBool, {});
    const uint32_t float_type = declared.type(spv::OpTypeFloat, { 32 });
    const uint32_t vec4_type = declared.type(spv::OpTypeVector, { float_type, 4 });
    const auto real = [&declared, float_type](float value) {
        return declared.constant(float_type, std::bit_cast<uint32_t>(value));
    };

    uint32_t frag_coord = module->frag_coord.value_or(0);
    const bool needs_coord = by_depth || pass == FragmentPass::Accumulate;
    if (needs_coord && frag_coord == 0) {
        const uint32_t pointer = declared.type(spv::OpTypePointer, { spv::StorageClassInput, vec4_type });
        frag_coord = declared.variable(pointer, spv::StorageClassInput);
        emit(annotations, spv::OpDecorate, { frag_coord, spv::DecorationBuiltIn, spv::BuiltInFragCoord });
    }
    if (needs_coord && std::ranges::find(interface, frag_coord) == interface.end()) {
        interface.push_back(frag_coord);
    }

    const uint32_t replacement = declared.id();
    Words body;
    emit(body, spv::OpFunction, { void_type, replacement, spv::FunctionControlMaskNone, function_type });
    emit(body, spv::OpLabel, { declared.id() });

    const auto call = [&] { emit(body, spv::OpFunctionCall, { void_type, declared.id(), module->entry }); };
    const auto value = [&](spv::Op op, uint32_t type, std::initializer_list<uint32_t> operands) {
        const uint32_t result = declared.id();
        Words line { type, result };
        line.insert(line.end(), operands);
        emit(body, op, std::span<const uint32_t> { line });
        return result;
    };
    const auto discard_when = [&](uint32_t condition) {
        const uint32_t drop = declared.id();
        const uint32_t keep = declared.id();
        emit(body, spv::OpSelectionMerge, { keep, spv::SelectionControlMaskNone });
        emit(body, spv::OpBranchConditional, { condition, drop, keep });
        emit(body, spv::OpLabel, { drop });
        emit(body, spv::OpKill, {});
        emit(body, spv::OpLabel, { keep });
    };

    if (by_depth) {
        const uint32_t int_type = declared.type(spv::OpTypeInt, { 32, 1 });
        const uint32_t ivec2_type = declared.type(spv::OpTypeVector, { int_type, 2 });
        const uint32_t image_type = declared.type(spv::OpTypeImage,
            { float_type, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown });
        const uint32_t sampled_type = declared.type(spv::OpTypeSampledImage, { image_type });
        const uint32_t pointer = declared.type(spv::OpTypePointer, { spv::StorageClassUniformConstant, sampled_type });
        const uint32_t nearest = declared.variable(pointer, spv::StorageClassUniformConstant);
        emit(annotations, spv::OpDecorate, { nearest, spv::DecorationDescriptorSet, 0 });
        emit(annotations, spv::OpDecorate, { nearest, spv::DecorationBinding, depth_binding });
        if (code[k_version_word] >= k_version_1_4) {
            interface.push_back(nearest);
        }
        const uint32_t level = declared.constant(int_type, 0);

        const uint32_t coord = value(spv::OpLoad, vec4_type, { frag_coord });
        const uint32_t x = value(spv::OpCompositeExtract, float_type, { coord, 0 });
        const uint32_t y = value(spv::OpCompositeExtract, float_type, { coord, 1 });
        const uint32_t depth = value(spv::OpCompositeExtract, float_type, { coord, 2 });
        const uint32_t column = value(spv::OpConvertFToS, int_type, { x });
        const uint32_t row = value(spv::OpConvertFToS, int_type, { y });
        const uint32_t texel = value(spv::OpCompositeConstruct, ivec2_type, { column, row });
        const uint32_t combined = value(spv::OpLoad, sampled_type, { nearest });
        const uint32_t image = value(spv::OpImage, image_type, { combined });
        const uint32_t fetched = value(spv::OpImageFetch, vec4_type, { image, texel, spv::ImageOperandsLodMask, level });
        const uint32_t surface = value(spv::OpCompositeExtract, float_type, { fetched, 0 });
        uint32_t outside = value(pass == FragmentPass::Front ? spv::OpFOrdGreaterThan : spv::OpFOrdLessThanEqual,
            bool_type, { depth, surface });
        if (pass == FragmentPass::Beyond) {
            const uint32_t drawn = value(spv::OpFOrdLessThan, bool_type, { surface, real(1.0F) });
            outside = value(spv::OpLogicalAnd, bool_type, { outside, drawn });
        }
        discard_when(outside);
        call();
    } else {
        call();
        const uint32_t color = value(spv::OpLoad, vec4_type, { *module->color });
        const uint32_t alpha = value(spv::OpCompositeExtract, float_type, { color, 3 });
        const uint32_t cutoff = real(k_opaque_alpha);

        if (pass == FragmentPass::Solid) {
            discard_when(value(spv::OpFOrdLessThan, bool_type, { alpha, cutoff }));
            const uint32_t opaque = value(spv::OpCompositeInsert, vec4_type, { real(1.0F), color, 3 });
            emit(body, spv::OpStore, { *module->color, opaque });
        } else {
            const uint32_t solid = value(spv::OpFOrdGreaterThanEqual, bool_type, { alpha, cutoff });
            const uint32_t empty = value(spv::OpFOrdLessThanEqual, bool_type, { alpha, real(0.0F) });
            discard_when(value(spv::OpLogicalOr, bool_type, { solid, empty }));
        }

        if (pass == FragmentPass::Accumulate) {
            const uint32_t pointer = declared.type(spv::OpTypePointer, { spv::StorageClassOutput, vec4_type });
            const uint32_t coverage = declared.variable(pointer, spv::StorageClassOutput);
            emit(annotations, spv::OpDecorate, { coverage, spv::DecorationLocation, 1 });
            interface.push_back(coverage);

            const uint32_t coord = value(spv::OpLoad, vec4_type, { frag_coord });
            const uint32_t depth = value(spv::OpCompositeExtract, float_type, { coord, 2 });
            const uint32_t near = value(spv::OpFSub, float_type, { real(1.0F), depth });
            const uint32_t squared = value(spv::OpFMul, float_type, { near, near });
            const uint32_t cubed = value(spv::OpFMul, float_type, { squared, near });
            const uint32_t scaled = value(spv::OpFMul, float_type, { cubed, real(k_weight_scale) });
            const uint32_t floor = real(k_weight_floor);
            const uint32_t above = value(spv::OpFOrdGreaterThan, bool_type, { scaled, floor });
            const uint32_t weight = value(spv::OpSelect, float_type, { above, scaled, floor });
            const uint32_t factor = value(spv::OpFMul, float_type, { alpha, value(spv::OpFMul, float_type, { alpha, weight }) });
            const uint32_t unit = value(spv::OpCompositeInsert, vec4_type, { real(1.0F), color, 3 });
            const uint32_t gathered = value(spv::OpVectorTimesScalar, vec4_type, { unit, factor });
            const uint32_t revealed = value(spv::OpCompositeConstruct, vec4_type, { alpha, alpha, alpha, alpha });
            emit(body, spv::OpStore, { *module->color, gathered });
            emit(body, spv::OpStore, { coverage, revealed });
        }
    }

    emit(body, spv::OpReturn, {});
    emit(body, spv::OpFunctionEnd, {});

    Words rewritten(code.begin(), code.begin() + k_header_words);
    bool annotated = false;
    bool declared_added = false;
    for (const auto& held : *instructions) {
        if (!annotated && declares_global(held.op)) {
            rewritten.insert(rewritten.end(), annotations.begin(), annotations.end());
            annotated = true;
        }
        if (!declared_added && held.op == spv::OpFunction) {
            rewritten.insert(rewritten.end(), declared.words().begin(), declared.words().end());
            declared_added = true;
        }

        if (held.op == spv::OpEntryPoint && held.operands[1] == module->entry) {
            const auto name_words = literal_string(held.operands.subspan(2)).second;
            Words line { held.operands[0], replacement };
            const auto name = held.operands.subspan(2, name_words);
            line.insert(line.end(), name.begin(), name.end());
            line.insert(line.end(), interface.begin(), interface.end());
            emit(rewritten, held.op, std::span<const uint32_t> { line });
        } else if ((held.op == spv::OpExecutionMode || held.op == spv::OpExecutionModeId)
            && held.operands[0] == module->entry) {
            Words line(held.operands.begin(), held.operands.end());
            line[0] = replacement;
            emit(rewritten, held.op, std::span<const uint32_t> { line });
        } else {
            const auto whole = code.subspan(held.offset, held.operands.size() + 1);
            rewritten.insert(rewritten.end(), whole.begin(), whole.end());
        }
    }
    rewritten.insert(rewritten.end(), body.begin(), body.end());
    rewritten[k_bound_word] = declared.bound();
    return rewritten;
}

} // namespace MayaFlux::Portal::Graphics
