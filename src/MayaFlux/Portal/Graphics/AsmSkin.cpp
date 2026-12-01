#include "ShaderSpec.hpp"

/**
 * @file AsmSkin.cpp
 * @brief SPIR-V assembly emitter of KernelTemplate::Skin.
 *
 * One thread deforms one vertex. It first adds to the rest record each morph target's difference by
 * that target's weight, in a loop over target_count. It then blends the palette entries of the
 * vertex's joints, any number of them, by their weights, adding the identity for whatever weight is
 * left over, so a vertex no joint moves stays where it is. With dual_quaternion zero the entries are
 * matrices and are summed. Otherwise each holds a stretch, a translation and a quaternion: the
 * stretches are summed, the rotations and translations are summed as dual quaternions, each turned
 * to the half of the sum so far, and the normalised result follows the stretch. With it two, both
 * are made, the matrices from palette_base and the packed entries from dual_base further on, and
 * each element moves from the first to the second by the vertex's share. The blended matrix
 * carries the position, its upper 3x3 carries the tangent, and the
 * cofactor of that 3x3 carries the normal, which is exact under non uniform scale and needs no
 * inverse. The tangent's handedness follows the sign of the 3x3's determinant.
 */

namespace MayaFlux::Portal::Graphics::detail {

namespace {

    using Id = std::string;

    struct Vec3 {
        Id x;
        Id y;
        Id z;
    };

    constexpr uint32_t k_rest_words = 10;
    constexpr uint32_t k_delta_words = 9;
    constexpr uint32_t k_normal_word = 10;
    constexpr uint32_t k_tangent_word = 13;

    class SkinBuilder {
    public:
        [[nodiscard]] std::string build(const ShaderSpec& spec)
        {
            const std::string& rest = spec.bindings[0].name;
            const std::string& joints = spec.bindings[1].name;
            const std::string& weights = spec.bindings[2].name;
            const std::string& palette = spec.bindings[3].name;
            const std::string& vertices = spec.bindings[4].name;
            const std::string& deltas = spec.bindings[5].name;
            const std::string& morph_weights = spec.bindings[6].name;
            const std::string& ranges = spec.bindings[7].name;
            const std::string& shares = spec.bindings[8].name;

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";

            const Id v = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%gid_var" }), "0" });
            const Id first = push_constant(0);
            const Id count = push_constant(1);
            const Id stride = push_constant(2);
            const Id base = push_constant(3);
            const Id targets = push_constant(4);
            const Id dual_flag = push_constant(5);
            const Id dual_base = push_constant(6);

            const Id inside = ins("%bool", "OpULessThan", { v, count });
            m_text += "OpSelectionMerge %sk_end None\n";
            m_text += "OpBranchConditional " + inside + " %sk_body %sk_end\n";
            m_text += "%sk_body = OpLabel\n";

            const Id rest_base = umul(v, u(k_rest_words));
            std::array<Id, 10> r;
            for (uint32_t i = 0; i < k_rest_words; ++i) {
                r[i] = load_f32(rest, uadd(rest_base, u(i)));
            }

            const Id zero = u(0);
            const Id one = u(1);
            m_text += "OpBranch %sk_morph_pre\n";
            m_text += "%sk_morph_pre = OpLabel\n";
            m_text += "OpBranch %sk_morph_head\n";
            m_text += "%sk_morph_head = OpLabel\n";
            m_text += "%sk_t = OpPhi %u32 " + zero + " %sk_morph_pre %sk_t_next %sk_morph_next\n";
            std::array<Id, k_delta_words> morphed;
            for (uint32_t i = 0; i < k_delta_words; ++i) {
                morphed[i] = "%sk_acc" + std::to_string(i);
                m_text += morphed[i] + " = OpPhi %f32 " + r[i] + " %sk_morph_pre %sk_sum" + std::to_string(i) + " %sk_morph_next\n";
            }
            const Id more = ins("%bool", "OpULessThan", { "%sk_t", targets });
            m_text += "OpLoopMerge %sk_morph_done %sk_morph_next None\n";
            m_text += "OpBranchConditional " + more + " %sk_morph_body %sk_morph_done\n";
            m_text += "%sk_morph_body = OpLabel\n";
            const Id weight_t = load_f32(morph_weights, "%sk_t");
            const Id delta_base = umul(uadd(umul("%sk_t", count), v), u(k_delta_words));
            for (uint32_t i = 0; i < k_delta_words; ++i) {
                const Id scaled = fmul(weight_t, load_f32(deltas, uadd(delta_base, u(i))));
                m_text += "%sk_sum" + std::to_string(i) + " = OpFAdd %f32 " + morphed[i] + " " + scaled + "\n";
            }
            m_text += "OpBranch %sk_morph_next\n";
            m_text += "%sk_morph_next = OpLabel\n";
            m_text += "%sk_t_next = OpIAdd %u32 %sk_t " + one + "\n";
            m_text += "OpBranch %sk_morph_head\n";
            m_text += "%sk_morph_done = OpLabel\n";
            for (uint32_t i = 0; i < k_delta_words; ++i) {
                r[i] = morphed[i];
            }

            const Id begin = load_u32(ranges, v);
            const Id end = load_u32(ranges, uadd(v, one));
            const Id two = u(2);
            const Id mixed = ins("%bool", "OpIEqual", { dual_flag, two });
            m_text += "OpSelectionMerge %sk_blended None\n";
            m_text += "OpBranchConditional " + mixed + " %sk_mix %sk_one\n";

            const Influences influences { joints, weights, palette, begin, end, base };

            m_text += "%sk_mix = OpLabel\n";
            const Influences packed { joints, weights, palette, begin, end, uadd(base, dual_base) };
            m_text += "OpBranch %sk_mixlin_pre\n";
            const std::array<Id, 16> mix_linear = blend_matrices(influences, "mixlin", "%sk_mixdq_pre");
            const std::array<Id, 16> mix_turned = blend_dual_quaternions(packed, "mixdq", "%sk_mix_join");
            m_text += "%sk_mix_join = OpLabel\n";
            const Id share = load_f32(shares, v);
            std::array<Id, 16> between;
            for (const uint32_t e : k_elements) {
                between[e] = fadd(mix_linear[e], fmul(share, fsub(mix_turned[e], mix_linear[e])));
            }
            m_text += "OpBranch %sk_blended\n";

            m_text += "%sk_one = OpLabel\n";
            const Id dual = ins("%bool", "OpINotEqual", { dual_flag, zero });
            m_text += "OpSelectionMerge %sk_one_done None\n";
            m_text += "OpBranchConditional " + dual + " %sk_dq_pre %sk_lin_pre\n";
            const std::array<Id, 16> linear = blend_matrices(influences, "lin", "%sk_one_done");
            const std::array<Id, 16> turned = blend_dual_quaternions(influences, "dq", "%sk_one_done");
            m_text += "%sk_one_done = OpLabel\n";
            std::array<Id, 16> single;
            for (const uint32_t e : k_elements) {
                single[e] = ins("%f32", "OpPhi", { linear[e], "%sk_lin_end", turned[e], "%sk_dq_end" });
            }
            m_text += "OpBranch %sk_blended\n";

            m_text += "%sk_blended = OpLabel\n";
            std::array<Id, 16> m;
            for (const uint32_t e : k_elements) {
                m[e] = ins("%f32", "OpPhi", { between[e], "%sk_mix_join", single[e], "%sk_one_done" });
            }

            const Vec3 a0 { m[0], m[1], m[2] };
            const Vec3 a1 { m[4], m[5], m[6] };
            const Vec3 a2 { m[8], m[9], m[10] };
            const Vec3 translation { m[12], m[13], m[14] };

            const Vec3 position = add3(add3(scale3(a0, r[0]), scale3(a1, r[1])), add3(scale3(a2, r[2]), translation));

            const Vec3 c0 = cross3(a1, a2);
            const Vec3 c1 = cross3(a2, a0);
            const Vec3 c2 = cross3(a0, a1);
            const Vec3 normal = normalise3(add3(add3(scale3(c0, r[3]), scale3(c1, r[4])), scale3(c2, r[5])));

            const Vec3 tangent = normalise3(add3(add3(scale3(a0, r[6]), scale3(a1, r[7])), scale3(a2, r[8])));
            const Id mirrored = ins("%bool", "OpFOrdLessThan", { dot3(a0, c0), f(0.0F) });
            const Id handedness = fmul(r[9], ins("%f32", "OpSelect", { mirrored, f(-1.0F), f(1.0F) }));

            const Id out = umul(uadd(first, v), stride);
            store_f32(vertices, uadd(out, u(0)), position.x);
            store_f32(vertices, uadd(out, u(1)), position.y);
            store_f32(vertices, uadd(out, u(2)), position.z);
            store_f32(vertices, uadd(out, u(k_normal_word)), normal.x);
            store_f32(vertices, uadd(out, u(k_normal_word + 1)), normal.y);
            store_f32(vertices, uadd(out, u(k_normal_word + 2)), normal.z);
            store_f32(vertices, uadd(out, u(k_tangent_word)), tangent.x);
            store_f32(vertices, uadd(out, u(k_tangent_word + 1)), tangent.y);
            store_f32(vertices, uadd(out, u(k_tangent_word + 2)), tangent.z);
            store_f32(vertices, uadd(out, u(k_tangent_word + 3)), handedness);

            m_text += "OpBranch %sk_end\n";
            m_text += "%sk_end = OpLabel\n";
            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";
            return declarations() + m_text;
        }

    private:
        static constexpr std::array<uint32_t, 12> k_elements { 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14 };

        struct Influences {
            const std::string& joints;
            const std::string& weights;
            const std::string& palette;
            Id begin;
            Id end;
            Id base;
        };

        /**
         * A loop over a vertex's influences that carries running sums, each starting at zero.
         * @p body takes the palette index of the joint's first word and its weight, and returns
         * each sum's new value. The sums are named by the returned ids after the loop.
         */
        std::vector<Id> influence_loop(const std::string& name, const Influences& in, size_t sums,
            const std::function<std::vector<Id>(const Id&, const Id&, const std::vector<Id>&)>& body)
        {
            const std::string at = "%sk_" + name;
            std::vector<Id> held(sums);
            std::vector<Id> next(sums);
            for (size_t k = 0; k < sums; ++k) {
                held[k] = at + "_acc" + std::to_string(k);
                next[k] = at + "_sum" + std::to_string(k);
            }

            const Id zero = f(0.0F);
            m_text += "OpBranch " + at + "_head\n";
            m_text += at + "_head = OpLabel\n";
            m_text += at + "_i = OpPhi %u32 " + in.begin + " " + at + "_pre " + at + "_i_next " + at + "_next\n";
            for (size_t k = 0; k < sums; ++k) {
                m_text += held[k] + " = OpPhi %f32 " + zero + " " + at + "_pre " + next[k] + " " + at + "_next\n";
            }
            const Id more = ins("%bool", "OpULessThan", { at + "_i", in.end });
            m_text += "OpLoopMerge " + at + "_done " + at + "_next None\n";
            m_text += "OpBranchConditional " + more + " " + at + "_body " + at + "_done\n";
            m_text += at + "_body = OpLabel\n";
            const Id joint = load_u32(in.joints, at + "_i");
            const Id weight = load_f32(in.weights, at + "_i");
            const Id entry = umul(uadd(in.base, joint), u(16));
            const std::vector<Id> values = body(entry, weight, held);
            for (size_t k = 0; k < sums; ++k) {
                m_text += next[k] + " = OpCopyObject %f32 " + values[k] + "\n";
            }
            m_text += "OpBranch " + at + "_next\n";
            m_text += at + "_next = OpLabel\n";
            m_text += at + "_i_next = OpIAdd %u32 " + at + "_i " + u(1) + "\n";
            m_text += "OpBranch " + at + "_head\n";
            m_text += at + "_done = OpLabel\n";
            return held;
        }

        /** The weighted sum of the joint matrices, in blocks of @p name from its pre to its end, then to @p next. */
        std::array<Id, 16> blend_matrices(const Influences& in, const std::string& name, const std::string& next)
        {
            m_text += "%sk_" + name + "_pre = OpLabel\n";
            const auto sums = influence_loop(name, in, k_elements.size() + 1,
                [&](const Id& entry, const Id& weight, const std::vector<Id>& held) {
                    std::vector<Id> values;
                    for (size_t k = 0; k < k_elements.size(); ++k) {
                        values.push_back(fadd(held[k], fmul(weight, load_f32(in.palette, uadd(entry, u(k_elements[k]))))));
                    }
                    values.push_back(fadd(held.back(), weight));
                    return values;
                });

            const Id leftover = fsub(f(1.0F), sums.back());
            std::array<Id, 16> m;
            for (size_t k = 0; k < k_elements.size(); ++k) {
                const uint32_t e = k_elements[k];
                m[e] = e == 0 || e == 5 || e == 10 ? fadd(sums[k], leftover) : sums[k];
            }
            m_text += "OpBranch %sk_" + name + "_end\n";
            m_text += "%sk_" + name + "_end = OpLabel\n";
            m_text += "OpBranch " + next + "\n";
            return m;
        }

        /** The dual quaternion blend after the summed stretch, in blocks of @p name as blend_matrices(). */
        std::array<Id, 16> blend_dual_quaternions(const Influences& in, const std::string& name, const std::string& next)
        {
            constexpr std::array<uint32_t, 9> stretch_words { 0, 1, 2, 4, 5, 6, 8, 9, 10 };
            constexpr std::array<uint32_t, 3> translation_words { 3, 7, 11 };
            constexpr size_t k_stretch = 0;
            constexpr size_t k_real = 9;
            constexpr size_t k_dual = 13;
            constexpr size_t k_total = 17;

            m_text += "%sk_" + name + "_pre = OpLabel\n";
            const auto sums = influence_loop(name, in, k_total + 1,
                [&](const Id& entry, const Id& weight, const std::vector<Id>& held) {
                    const auto word = [&](uint32_t at) { return load_f32(in.palette, uadd(entry, u(at))); };
                    std::vector<Id> values(k_total + 1);
                    for (size_t k = 0; k < stretch_words.size(); ++k) {
                        values[k_stretch + k] = fadd(held[k_stretch + k], fmul(weight, word(stretch_words[k])));
                    }

                    const Vec3 t { word(translation_words[0]), word(translation_words[1]), word(translation_words[2]) };
                    const Vec3 q { word(12), word(13), word(14) };
                    const Id qw = word(15);
                    const Vec3 half = scale3(add3(scale3(t, qw), cross3(t, q)), f(0.5F));
                    const Id half_w = fmul(f(-0.5F), dot3(t, q));

                    const Id facing = fadd(dot3({ held[k_real], held[k_real + 1], held[k_real + 2] }, q),
                        fmul(held[k_real + 3], qw));
                    const Id against = ins("%bool", "OpFOrdLessThan", { facing, f(0.0F) });
                    const Id signed_weight = fmul(weight, ins("%f32", "OpSelect", { against, f(-1.0F), f(1.0F) }));

                    const std::array<Id, 4> real { q.x, q.y, q.z, qw };
                    const std::array<Id, 4> dual { half.x, half.y, half.z, half_w };
                    for (size_t c = 0; c < 4; ++c) {
                        values[k_real + c] = fadd(held[k_real + c], fmul(signed_weight, real[c]));
                        values[k_dual + c] = fadd(held[k_dual + c], fmul(signed_weight, dual[c]));
                    }
                    values[k_total] = fadd(held[k_total], weight);
                    return values;
                });

            const Id leftover = fsub(f(1.0F), sums[k_total]);
            const Id against = ins("%bool", "OpFOrdLessThan", { sums[k_real + 3], f(0.0F) });
            const Id rest_weight = fmul(leftover, ins("%f32", "OpSelect", { against, f(-1.0F), f(1.0F) }));

            std::array<Id, 9> stretch;
            for (size_t k = 0; k < stretch.size(); ++k) {
                stretch[k] = k % 4 == 0 ? fadd(sums[k_stretch + k], leftover) : sums[k_stretch + k];
            }

            const std::array<Id, 4> summed { sums[k_real], sums[k_real + 1], sums[k_real + 2],
                fadd(sums[k_real + 3], rest_weight) };
            const Id length_squared = fadd(dot3({ summed[0], summed[1], summed[2] }, { summed[0], summed[1], summed[2] }),
                fmul(summed[3], summed[3]));
            const Id positive = ins("%bool", "OpFOrdGreaterThan", { length_squared, f(0.0F) });
            const Id inverse = ins("%f32", "OpSelect",
                { positive, ins("%f32", "OpExtInst", { "%glsl", "InverseSqrt", length_squared }), f(1.0F) });

            const Vec3 r = scale3({ summed[0], summed[1], summed[2] }, inverse);
            const Id rw = fmul(summed[3], inverse);
            const Vec3 d = scale3({ sums[k_dual], sums[k_dual + 1], sums[k_dual + 2] }, inverse);
            const Id dw = fmul(sums[k_dual + 3], inverse);

            const Vec3 moved = add3(scale3(d, rw), cross3(r, d));
            const Vec3 translation = scale3(sub3(moved, scale3(r, dw)), f(2.0F));

            const auto twice = [&](const Id& value) { return fmul(f(2.0F), value); };
            const Id xx = fmul(r.x, r.x);
            const Id yy = fmul(r.y, r.y);
            const Id zz = fmul(r.z, r.z);
            const Id xy = fmul(r.x, r.y);
            const Id xz = fmul(r.x, r.z);
            const Id yz = fmul(r.y, r.z);
            const Id xw = fmul(r.x, rw);
            const Id yw = fmul(r.y, rw);
            const Id zw = fmul(r.z, rw);
            const std::array<Vec3, 3> rotation { {
                { fsub(f(1.0F), twice(fadd(yy, zz))), twice(fadd(xy, zw)), twice(fsub(xz, yw)) },
                { twice(fsub(xy, zw)), fsub(f(1.0F), twice(fadd(xx, zz))), twice(fadd(yz, xw)) },
                { twice(fadd(xz, yw)), twice(fsub(yz, xw)), fsub(f(1.0F), twice(fadd(xx, yy))) },
            } };

            std::array<Id, 16> m;
            for (uint32_t column = 0; column < 3; ++column) {
                const Vec3 made = add3(add3(scale3(rotation[0], stretch[column * 3]), scale3(rotation[1], stretch[column * 3 + 1])),
                    scale3(rotation[2], stretch[column * 3 + 2]));
                m[column * 4] = made.x;
                m[column * 4 + 1] = made.y;
                m[column * 4 + 2] = made.z;
            }
            m[12] = translation.x;
            m[13] = translation.y;
            m[14] = translation.z;
            m_text += "OpBranch %sk_" + name + "_end\n";
            m_text += "%sk_" + name + "_end = OpLabel\n";
            m_text += "OpBranch " + next + "\n";
            return m;
        }

        std::string m_text;
        std::set<uint32_t> m_words;
        std::set<float> m_floats;
        uint32_t m_next { 0 };

        [[nodiscard]] static std::string float_name(float value)
        {
            std::string name = "%sk_f" + std::format("{}", value);
            std::ranges::replace(name, '-', 'n');
            std::ranges::replace(name, '.', 'p');
            return name;
        }

        [[nodiscard]] std::string declarations() const
        {
            std::string out;
            for (const uint32_t value : m_words) {
                out += "%sk_u" + std::to_string(value) + " = OpConstant %u32 " + std::to_string(value) + "\n";
            }
            for (const float value : m_floats) {
                out += float_name(value) + " = OpConstant %f32 " + std::format("{:.1f}", value) + "\n";
            }
            return out;
        }

        Id u(uint32_t value)
        {
            m_words.insert(value);
            return "%sk_u" + std::to_string(value);
        }

        Id f(float value)
        {
            m_floats.insert(value);
            return float_name(value);
        }

        Id ins(std::string_view type, std::string_view opcode, std::initializer_list<std::string_view> args)
        {
            Id id = "%sk" + std::to_string(m_next++);
            m_text += id + " = " + std::string(opcode) + " " + std::string(type);
            for (const auto& arg : args) {
                m_text += ' ';
                m_text += arg;
            }
            m_text += '\n';
            return id;
        }

        Id push_constant(uint32_t member)
        {
            return ins("%u32", "OpLoad", { ins("%ppc_u32", "OpAccessChain", { "%pc", u(member) }) });
        }

        Id load_f32(const std::string& binding, const Id& index)
        {
            return ins("%f32", "OpLoad", { ins("%pelem_" + binding, "OpAccessChain", { "%buf_" + binding, "%c0u", index }) });
        }

        Id load_u32(const std::string& binding, const Id& index)
        {
            return ins("%u32", "OpLoad", { ins("%pelem_" + binding, "OpAccessChain", { "%buf_" + binding, "%c0u", index }) });
        }

        void store_f32(const std::string& binding, const Id& index, const Id& value)
        {
            const Id pointer = ins("%pelem_" + binding, "OpAccessChain", { "%buf_" + binding, "%c0u", index });
            m_text += "OpStore " + pointer + " " + value + "\n";
        }

        Id uadd(const Id& a, const Id& b) { return ins("%u32", "OpIAdd", { a, b }); }
        Id umul(const Id& a, const Id& b) { return ins("%u32", "OpIMul", { a, b }); }
        Id fadd(const Id& a, const Id& b) { return ins("%f32", "OpFAdd", { a, b }); }
        Id fsub(const Id& a, const Id& b) { return ins("%f32", "OpFSub", { a, b }); }
        Id fmul(const Id& a, const Id& b) { return ins("%f32", "OpFMul", { a, b }); }

        Vec3 add3(const Vec3& a, const Vec3& b) { return { fadd(a.x, b.x), fadd(a.y, b.y), fadd(a.z, b.z) }; }
        Vec3 sub3(const Vec3& a, const Vec3& b) { return { fsub(a.x, b.x), fsub(a.y, b.y), fsub(a.z, b.z) }; }
        Vec3 scale3(const Vec3& a, const Id& s) { return { fmul(a.x, s), fmul(a.y, s), fmul(a.z, s) }; }

        Vec3 cross3(const Vec3& a, const Vec3& b)
        {
            return {
                fsub(fmul(a.y, b.z), fmul(a.z, b.y)),
                fsub(fmul(a.z, b.x), fmul(a.x, b.z)),
                fsub(fmul(a.x, b.y), fmul(a.y, b.x)),
            };
        }

        Id dot3(const Vec3& a, const Vec3& b)
        {
            return fadd(fadd(fmul(a.x, b.x), fmul(a.y, b.y)), fmul(a.z, b.z));
        }

        Vec3 normalise3(const Vec3& a)
        {
            const Id length_squared = dot3(a, a);
            const Id positive = ins("%bool", "OpFOrdGreaterThan", { length_squared, f(0.0F) });
            const Id inverse = ins("%f32", "OpExtInst", { "%glsl", "InverseSqrt", length_squared });
            return scale3(a, ins("%f32", "OpSelect", { positive, inverse, f(1.0F) }));
        }
    };

} // namespace

std::string emit_skin(const ShaderSpec& spec)
{
    using Format = Kakshya::GpuDataFormat;
    constexpr std::array<Format, 9> formats {
        Format::FLOAT32, Format::UINT32, Format::FLOAT32, Format::FLOAT32,
        Format::FLOAT32, Format::FLOAT32, Format::FLOAT32, Format::UINT32, Format::FLOAT32
    };

    bool shaped = spec.bindings.size() == formats.size() && spec.pc_fields.size() == 7;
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

    SkinBuilder builder;
    return builder.build(spec);
}

} // namespace MayaFlux::Portal::Graphics::detail
