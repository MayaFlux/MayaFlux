#include "ShaderSpec.hpp"

#include <bit>

namespace MayaFlux::Portal::Graphics::detail {

namespace {

    using Id = std::string;

    [[nodiscard]] constexpr bool word_pair_unary_op(WordPairOp op) noexcept
    {
        return op == WordPairOp::Sqrt || op == WordPairOp::ToFloat32 || op == WordPairOp::PairPower;
    }

    struct Word64 {
        Word64(Id low, Id high)
            : lo(std::move(low))
            , hi(std::move(high))
        {
        }

        Id lo;
        Id hi;
    };

    struct Shifted {
        Shifted(Word64 shifted, Id lost)
            : value(std::move(shifted))
            , sticky(std::move(lost))
        {
        }

        Word64 value;
        Id sticky;
    };

    class Builder {
    public:
        [[nodiscard]] SoftDoubleModule finish(const SoftDoubleUse& use)
        {
            if (use.add) {
                emit_add();
            }
            if (use.mul) {
                emit_mul();
            }
            if (use.div) {
                emit_div();
            }
            if (use.sqrt) {
                emit_sqrt();
            }
            if (use.to_float32) {
                emit_to_float32();
            }
            if (use.less) {
                emit_less();
            }

            SoftDoubleModule out;
            out.declarations = declarations();
            out.functions = std::move(m_text);
            return out;
        }

        [[nodiscard]] std::string fft(const ShaderSpec& spec)
        {
            const uint32_t points = spec.points;
            const uint32_t local = spec.workgroup_size[0];
            uint32_t stages = 0;
            while ((1U << stages) < points) {
                ++stages;
            }
            const bool power = spec.spectrum == SpectrumOutput::Power;
            const bool projection = spec.spectrum == SpectrumOutput::Projection;
            const uint32_t descriptors = spec.descriptors;
            const std::string& values = spec.bindings[0].name;
            const std::string& twiddle = spec.bindings[1].name;
            const std::string& window = spec.bindings[2].name;
            const std::string& result = spec.bindings[3].name;
            const std::string weights = projection ? spec.bindings[4].name : std::string {};

            k(points);
            emit_add();
            emit_mul();

            const auto load_global = [this, &spec](const std::string& binding, const Id& index) {
                return load_element(spec, binding, index);
            };
            const auto store_global = [this, &spec](const std::string& binding, const Id& index, const Id& value) {
                store_element(spec, binding, index, value);
            };
            const auto load_shared = [this](std::string_view array, const Id& index) {
                const Id pointer = ins("%fft_p_sh", "OpAccessChain", { array, index });
                return ins("%v2u32", "OpLoad", { pointer });
            };
            const auto store_shared = [this](std::string_view array, const Id& index, const Id& value) {
                const Id pointer = ins("%fft_p_sh", "OpAccessChain", { array, index });
                m_text += "OpStore " + pointer + " " + value + "\n";
            };
            const auto mulf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_mul, a, b });
            };
            const auto addf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_add, a, b });
            };
            const auto negf = [this](const Id& a) {
                const Word64 w = unpack(a);
                return pair(w.lo, bxor(w.hi, k(2147483648)));
            };
            const auto selv = [this](const Id& condition, const Id& a, const Id& b) {
                const Word64 wa = unpack(a);
                const Word64 wb = unpack(b);
                return pair(sel(condition, wa.lo, wb.lo), sel(condition, wa.hi, wb.hi));
            };
            const auto barrier = [this] {
                m_text += "OpControlBarrier " + k(2) + " " + k(2) + " " + k(264) + "\n";
            };
            const auto push_constant = [this, &spec](uint32_t member) {
                const Id pointer = ins("%ppc_u32", "OpAccessChain", { "%pc", push_member(spec, member) });
                return ins("%u32", "OpLoad", { pointer });
            };
            const auto bit_reverse = [this, stages](const Id& index) {
                Id reversed = k(0);
                for (uint32_t bit = 0; bit < stages; ++bit) {
                    reversed = bor(reversed, shl(band(shr(index, k(bit)), k(1)), k(stages - 1 - bit)));
                }
                return reversed;
            };

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";
            m_text += "%fft_i = OpVariable %fft_pf_u32 Function\n";
            m_text += "%fft_j = OpVariable %fft_pf_u32 Function\n";
            if (projection) {
                m_text += "%fft_acc = OpVariable %fft_pf_v2 Function\n";
                m_text += "%fft_kidx = OpVariable %fft_pf_u32 Function\n";
            }

            const Id local_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%lid_var" }), "0" });
            const Id window_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%wgid_var" }), "0" });
            const Id length = push_constant(0);
            const Id stride = push_constant(1);
            const Id offset = push_constant(2);
            const Id scale = pair(push_constant(3), push_constant(4));
            const Id base = word("OpIAdd", offset, word("OpIMul", window_id, stride));
            const Id zero = pair(k(0), k(0));

            const auto counted = [this](std::string_view tag, std::string_view counter, uint32_t count, const auto& body) {
                const std::string label = "%fft_" + std::string(tag);
                const std::string variable(counter);
                m_text += "OpStore " + variable + " " + k(0) + "\n";
                m_text += "OpBranch " + label + "h\n";
                m_text += label + "h = OpLabel\n";
                m_text += "OpLoopMerge " + label + "m " + label + "c None\n";
                m_text += "OpBranch " + label + "t\n";
                m_text += label + "t = OpLabel\n";
                const Id at = ins("%u32", "OpLoad", { variable });
                m_text += "OpBranchConditional " + ult(at, k(count)) + " " + label + "b " + label + "m\n";
                m_text += label + "b = OpLabel\n";
                body(at);
                m_text += "OpBranch " + label + "c\n";
                m_text += label + "c = OpLabel\n";
                m_text += "OpStore " + variable + " " + add(ins("%u32", "OpLoad", { variable }), k(1)) + "\n";
                m_text += "OpBranch " + label + "h\n";
                m_text += label + "m = OpLabel\n";
            };
            const auto lane = [this, &local_id, local](const Id& round) {
                return add(local_id, word("OpIMul", round, k(local)));
            };

            counted("lo", "%fft_i", points / local, [&](const Id& round) {
                const Id index = lane(round);
                const Id valid = ult(index, length);
                const Id element = word("OpIMul", add(base, index), k(2));
                const Id re_index = sel(valid, element, k(0));
                const Id im_index = sel(valid, add(element, k(1)), k(1));
                const Id coefficient = load_global(window, index);
                const Id re = selv(valid, mulf(load_global(values, re_index), coefficient), zero);
                const Id im = selv(valid, mulf(load_global(values, im_index), coefficient), zero);
                const Id destination = bit_reverse(index);
                store_shared("%fft_re", destination, re);
                store_shared("%fft_im", destination, im);
            });
            barrier();

            counted("sg", "%fft_i", stages, [&](const Id& below) {
                const Id half = shl(k(1), below);
                const Id half_mask = sub(half, k(1));
                const Id stage = add(below, k(1));
                const Id twiddle_shift = sub(k(stages - 1), below);
                counted("bt", "%fft_j", (points / 2) / local, [&](const Id& round) {
                    const Id pair_index = lane(round);
                    const Id within = band(pair_index, half_mask);
                    const Id first = add(shl(shr(pair_index, below), stage), within);
                    const Id second = add(first, half);
                    const Id twiddle_element = shl(shl(within, twiddle_shift), k(1));
                    const Id wr = load_global(twiddle, twiddle_element);
                    const Id wi = load_global(twiddle, add(twiddle_element, k(1)));

                    const Id x0r = load_shared("%fft_re", first);
                    const Id x0i = load_shared("%fft_im", first);
                    const Id x1r = load_shared("%fft_re", second);
                    const Id x1i = load_shared("%fft_im", second);

                    const Id tr = addf(mulf(wr, x1r), negf(mulf(wi, x1i)));
                    const Id ti = addf(mulf(wr, x1i), mulf(wi, x1r));

                    store_shared("%fft_re", first, addf(x0r, tr));
                    store_shared("%fft_im", first, addf(x0i, ti));
                    store_shared("%fft_re", second, addf(x0r, negf(tr)));
                    store_shared("%fft_im", second, addf(x0i, negf(ti)));
                });
                barrier();
            });

            if (projection) {
                const uint32_t bins = points / 2 + 1;
                counted("po", "%fft_i", (bins + local - 1) / local, [&](const Id& round) {
                    const Id bin = lane(round);
                    const Id inside = ult(bin, k(bins));
                    m_text += "OpSelectionMerge %fft_pm None\n";
                    m_text += "OpBranchConditional " + inside + " %fft_pw %fft_pm\n";
                    m_text += "%fft_pw = OpLabel\n";
                    const Id re = mulf(load_shared("%fft_re", bin), scale);
                    const Id im = mulf(load_shared("%fft_im", bin), scale);
                    store_shared("%fft_re", bin, addf(mulf(re, re), mulf(im, im)));
                    m_text += "OpBranch %fft_pm\n";
                    m_text += "%fft_pm = OpLabel\n";
                });
                barrier();

                const Id result_base = word("OpIMul", window_id, k(descriptors));
                counted("ro", "%fft_i", (descriptors + local - 1) / local, [&](const Id& round) {
                    const Id row = lane(round);
                    const Id inside = ult(row, k(descriptors));
                    m_text += "OpSelectionMerge %fft_dm None\n";
                    m_text += "OpBranchConditional " + inside + " %fft_dw %fft_dm\n";
                    m_text += "%fft_dw = OpLabel\n";
                    m_text += "OpStore %fft_acc " + zero + "\n";
                    m_text += "OpStore %fft_kidx " + k(0) + "\n";
                    m_text += "OpBranch %fft_lh\n";
                    m_text += "%fft_lh = OpLabel\n";
                    m_text += "OpLoopMerge %fft_lm %fft_lc None\n";
                    m_text += "OpBranch %fft_lt\n";
                    m_text += "%fft_lt = OpLabel\n";
                    const Id bin_now = ins("%u32", "OpLoad", { "%fft_kidx" });
                    const Id more = ult(bin_now, k(bins));
                    m_text += "OpBranchConditional " + more + " %fft_lb %fft_lm\n";
                    m_text += "%fft_lb = OpLabel\n";
                    const Id weight = load_global(weights, add(word("OpIMul", row, k(bins)), bin_now));
                    const Id power_now = load_shared("%fft_re", bin_now);
                    const Id running = ins("%v2u32", "OpLoad", { "%fft_acc" });
                    m_text += "OpStore %fft_acc " + addf(running, mulf(weight, power_now)) + "\n";
                    m_text += "OpBranch %fft_lc\n";
                    m_text += "%fft_lc = OpLabel\n";
                    const Id next = add(ins("%u32", "OpLoad", { "%fft_kidx" }), k(1));
                    m_text += "OpStore %fft_kidx " + next + "\n";
                    m_text += "OpBranch %fft_lh\n";
                    m_text += "%fft_lm = OpLabel\n";
                    store_global(result, add(result_base, row), ins("%v2u32", "OpLoad", { "%fft_acc" }));
                    m_text += "OpBranch %fft_dm\n";
                    m_text += "%fft_dm = OpLabel\n";
                });
            } else if (!power) {
                const Id out_base = word("OpIMul", window_id, k(points * 2));
                counted("co", "%fft_i", points / local, [&](const Id& round) {
                    const Id bin = lane(round);
                    const Id re = mulf(load_shared("%fft_re", bin), scale);
                    const Id im = mulf(load_shared("%fft_im", bin), scale);
                    const Id element = add(out_base, shl(bin, k(1)));
                    store_global(result, element, re);
                    store_global(result, add(element, k(1)), im);
                });
            } else {
                const uint32_t bins = points / 2 + 1;
                const Id out_base = word("OpIMul", window_id, k(bins));
                counted("po", "%fft_i", (bins + local - 1) / local, [&](const Id& round) {
                    const Id bin = lane(round);
                    const Id inside = ult(bin, k(bins));
                    m_text += "OpSelectionMerge %fft_pm None\n";
                    m_text += "OpBranchConditional " + inside + " %fft_pw %fft_pm\n";
                    m_text += "%fft_pw = OpLabel\n";
                    const Id re = mulf(load_shared("%fft_re", bin), scale);
                    const Id im = mulf(load_shared("%fft_im", bin), scale);
                    store_global(result, add(out_base, bin), addf(mulf(re, re), mulf(im, im)));
                    m_text += "OpBranch %fft_pm\n";
                    m_text += "%fft_pm = OpLabel\n";
                });
            }

            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";

            std::string globals;
            globals += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%fft_arr_t = OpTypeArray %v2u32 %sd_k" + std::to_string(points) + "\n";
            globals += "%fft_p_arr = OpTypePointer Workgroup %fft_arr_t\n";
            globals += "%fft_re = OpVariable %fft_p_arr Workgroup\n";
            globals += "%fft_im = OpVariable %fft_p_arr Workgroup\n";
            globals += "%fft_p_sh = OpTypePointer Workgroup %v2u32\n";
            globals += "%fft_pf_u32 = OpTypePointer Function %u32\n";
            if (projection) {
                globals += "%fft_pf_v2 = OpTypePointer Function %v2u32\n";
            }
            globals += "\n";
            return declarations() + globals + m_text;
        }

        [[nodiscard]] std::string lagged_pair(const ShaderSpec& spec)
        {
            const uint32_t local = spec.workgroup_size[0];
            const bool centred = spec.centred;
            const PairMap map = spec.pair_map;
            const std::string& values = spec.bindings[0].name;
            const std::string& result = spec.bindings[1].name;

            k(local);
            emit_add();
            if (map == PairMap::Product) {
                emit_mul();
            }
            if (centred) {
                emit_div();
            }

            const auto load_global = [this, &spec](const std::string& binding, const Id& index) {
                return load_element(spec, binding, index);
            };
            const auto store_global = [this, &spec](const std::string& binding, const Id& index, const Id& value) {
                store_element(spec, binding, index, value);
            };
            const auto load_shared = [this](const Id& index) {
                const Id pointer = ins("%lp_p_sh", "OpAccessChain", { "%lp_shared", index });
                return ins("%v2u32", "OpLoad", { pointer });
            };
            const auto store_shared = [this](const Id& index, const Id& value) {
                const Id pointer = ins("%lp_p_sh", "OpAccessChain", { "%lp_shared", index });
                m_text += "OpStore " + pointer + " " + value + "\n";
            };
            const auto mulf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_mul, a, b });
            };
            const auto addf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_add, a, b });
            };
            const auto divf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_div, a, b });
            };
            const auto negf = [this](const Id& a) {
                const Word64 w = unpack(a);
                return pair(w.lo, bxor(w.hi, k(2147483648)));
            };
            const auto barrier = [this] {
                m_text += "OpControlBarrier " + k(2) + " " + k(2) + " " + k(264) + "\n";
            };
            const auto push_constant = [this, &spec](uint32_t member) {
                const Id pointer = ins("%ppc_u32", "OpAccessChain", { "%pc", push_member(spec, member) });
                return ins("%u32", "OpLoad", { pointer });
            };
            const auto non_negative = [this](const Id& value) {
                const Word64 w = unpack(value);
                const Id all_ones = eq(band(shr(w.hi, k(20)), k(2047)), k(2047));
                const Id nan = land(all_ones, ne(bor(band(w.hi, k(1048575)), w.lo), k(0)));
                const Id sign_clear = eq(band(w.hi, k(2147483648)), k(0));
                const Id zero_value = eq(bor(shl(w.hi, k(1)), w.lo), k(0));
                return lor(zero_value, land(sign_clear, ins("%bool", "OpLogicalNot", { nan })));
            };

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";
            m_text += "%lp_acc = OpVariable %lp_pf_v2 Function\n";
            m_text += "%lp_k = OpVariable %lp_pf_u32 Function\n";

            const Id local_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%lid_var" }), "0" });
            const Id group = ins("%v3u32", "OpLoad", { "%wgid_var" });
            const Id lag_slot = ins("%u32", "OpCompositeExtract", { group, "0" });
            const Id window_id = ins("%u32", "OpCompositeExtract", { group, "1" });
            const Id length = push_constant(0);
            const Id stride = push_constant(1);
            const Id offset = push_constant(2);
            const Id first_lag = push_constant(3);
            const Id lag_count = push_constant(4);
            const Id length_value = pair(push_constant(5), push_constant(6));
            const Id lag = add(first_lag, lag_slot);
            const Id base = add(offset, word("OpIMul", window_id, stride));
            const Id terms = sel(ult(lag, length), sub(length, lag), k(0));
            const Id zero = pair(k(0), k(0));

            uint32_t counter = 0;
            const auto accumulate = [&](const Id& bound, const auto& element) {
                const std::string tag = std::to_string(counter++);
                m_text += "OpStore %lp_acc " + zero + "\n";
                m_text += "OpStore %lp_k " + local_id + "\n";
                m_text += "OpBranch %lp_h" + tag + "\n";
                m_text += "%lp_h" + tag + " = OpLabel\n";
                m_text += "OpLoopMerge %lp_m" + tag + " %lp_c" + tag + " None\n";
                m_text += "OpBranch %lp_t" + tag + "\n";
                m_text += "%lp_t" + tag + " = OpLabel\n";
                const Id index = ins("%u32", "OpLoad", { "%lp_k" });
                m_text += "OpBranchConditional " + ult(index, bound) + " %lp_b" + tag + " %lp_m" + tag + "\n";
                m_text += "%lp_b" + tag + " = OpLabel\n";
                const Id term = element(index);
                const Id running = ins("%v2u32", "OpLoad", { "%lp_acc" });
                m_text += "OpStore %lp_acc " + addf(running, term) + "\n";
                m_text += "OpBranch %lp_c" + tag + "\n";
                m_text += "%lp_c" + tag + " = OpLabel\n";
                const Id next = add(ins("%u32", "OpLoad", { "%lp_k" }), k(local));
                m_text += "OpStore %lp_k " + next + "\n";
                m_text += "OpBranch %lp_h" + tag + "\n";
                m_text += "%lp_m" + tag + " = OpLabel\n";
            };

            const auto combine = [&] {
                store_shared(local_id, ins("%v2u32", "OpLoad", { "%lp_acc" }));
                barrier();
                for (uint32_t span = local / 2; span >= 1; span /= 2) {
                    const std::string tag = std::to_string(counter++);
                    const Id active = ult(local_id, k(span));
                    m_text += "OpSelectionMerge %lp_sm" + tag + " None\n";
                    m_text += "OpBranchConditional " + active + " %lp_sw" + tag + " %lp_sm" + tag + "\n";
                    m_text += "%lp_sw" + tag + " = OpLabel\n";
                    const Id own = load_shared(local_id);
                    const Id partner = load_shared(add(local_id, k(span)));
                    store_shared(local_id, addf(own, partner));
                    m_text += "OpBranch %lp_sm" + tag + "\n";
                    m_text += "%lp_sm" + tag + " = OpLabel\n";
                    barrier();
                }
            };

            Id negative_mean = zero;
            if (centred) {
                accumulate(length, [&](const Id& index) { return load_global(values, add(base, index)); });
                combine();
                negative_mean = negf(divf(load_shared(k(0)), length_value));
                barrier();
            }

            accumulate(terms, [&](const Id& index) {
                const Id first_index = add(base, index);
                Id a = load_global(values, first_index);
                Id b = load_global(values, add(first_index, lag));
                if (centred) {
                    a = addf(a, negative_mean);
                    b = addf(b, negative_mean);
                }
                switch (map) {
                case PairMap::SignChange: {
                    const Id differs = test("OpLogicalNotEqual", non_negative(a), non_negative(b));
                    return pair(k(0), sel(differs, k(1072693248), k(0)));
                }
                case PairMap::AbsDifference: {
                    const Word64 d = unpack(addf(a, negf(b)));
                    return pair(d.lo, band(d.hi, k(2147483647)));
                }
                case PairMap::RectifiedDifference: {
                    const Id d = addf(b, negf(a));
                    const Word64 w = unpack(d);
                    const Id kept = non_negative(d);
                    return pair(sel(kept, w.lo, k(0)), sel(kept, w.hi, k(0)));
                }
                case PairMap::Product:
                default:
                    return mulf(a, b);
                }
            });
            combine();

            const Id first_invocation = eq(local_id, k(0));
            m_text += "OpSelectionMerge %lp_wm None\n";
            m_text += "OpBranchConditional " + first_invocation + " %lp_ww %lp_wm\n";
            m_text += "%lp_ww = OpLabel\n";
            store_global(result, add(word("OpIMul", window_id, lag_count), lag_slot), load_shared(k(0)));
            m_text += "OpBranch %lp_wm\n";
            m_text += "%lp_wm = OpLabel\n";
            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";

            std::string globals;
            globals += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%lp_arr_t = OpTypeArray %v2u32 %sd_k" + std::to_string(local) + "\n";
            globals += "%lp_p_arr = OpTypePointer Workgroup %lp_arr_t\n";
            globals += "%lp_shared = OpVariable %lp_p_arr Workgroup\n";
            globals += "%lp_p_sh = OpTypePointer Workgroup %v2u32\n";
            globals += "%lp_pf_v2 = OpTypePointer Function %v2u32\n";
            globals += "%lp_pf_u32 = OpTypePointer Function %u32\n";
            globals += "\n";
            return declarations() + globals + m_text;
        }

        [[nodiscard]] std::string word_pair_map(const ShaderSpec& spec)
        {
            const uint32_t local = spec.workgroup_size[0];
            const WordPairOp op = spec.word_op;
            const bool unary = word_pair_unary_op(op);
            const std::string& first = spec.bindings[0].name;
            const std::string& second = unary ? first : spec.bindings[1].name;
            const std::string& result = spec.bindings.back().name;

            k(local);
            switch (op) {
            case WordPairOp::Add:
                emit_add();
                break;
            case WordPairOp::Mul:
                emit_mul();
                break;
            case WordPairOp::Div:
                emit_div();
                break;
            case WordPairOp::Sqrt:
                emit_sqrt();
                break;
            case WordPairOp::ToFloat32:
                emit_to_float32();
                break;
            case WordPairOp::PairPower:
                emit_add();
                emit_mul();
                break;
            case WordPairOp::AtLeast:
                emit_less();
                break;
            }
            const std::string_view function = op == WordPairOp::Add ? soft_double_add
                : op == WordPairOp::Mul                               ? soft_double_mul
                : op == WordPairOp::Div                               ? soft_double_div
                : op == WordPairOp::Sqrt                              ? soft_double_sqrt
                                                                      : soft_double_to_float32;

            const auto load_global = [this, &spec](const std::string& binding, const Id& index) {
                return load_element(spec, binding, index);
            };

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";
            const Id local_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%lid_var" }), "0" });
            const Id group = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%wgid_var" }), "0" });
            const auto push_constant = [this, &spec](uint32_t member) {
                const Id pointer = ins("%ppc_u32", "OpAccessChain", { "%pc", push_member(spec, member) });
                return ins("%u32", "OpLoad", { pointer });
            };
            const Id count = push_constant(0);
            const Id repeat = unary ? Id {} : push_constant(1);
            const Id period = unary ? Id {} : push_constant(2);
            const Id index = add(word("OpIMul", group, k(local)), local_id);

            const Id inside = ult(index, count);
            m_text += "OpSelectionMerge %wm_end None\n";
            m_text += "OpBranchConditional " + inside + " %wm_body %wm_end\n";
            m_text += "%wm_body = OpLabel\n";
            const Id a = load_global(first, index);
            const Id b = unary ? a : load_global(second, word("OpUMod", word("OpUDiv", index, repeat), period));
            Id value;
            if (op == WordPairOp::ToFloat32) {
                value = ins("%f32", "OpBitcast", { ins("%u32", "OpFunctionCall", { function, a, b }) });
            } else if (op == WordPairOp::PairPower) {
                const Id other = load_global(first, bxor(index, k(1)));
                const auto square = [this](const Id& x) {
                    return ins("%v2u32", "OpFunctionCall", { soft_double_mul, x, x });
                };
                value = ins("%v2u32", "OpFunctionCall", { soft_double_add, square(a), square(other) });
            } else if (op == WordPairOp::AtLeast) {
                const Id below = ins("%bool", "OpFunctionCall", { soft_double_less, a, b });
                value = pair(k(0), sel(below, k(0), k(1072693248)));
            } else {
                value = ins("%v2u32", "OpFunctionCall", { function, a, b });
            }
            store_element(spec, result, index, value);
            m_text += "OpBranch %wm_end\n";
            m_text += "%wm_end = OpLabel\n";
            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";

            std::string globals;
            globals += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n\n";
            return declarations() + globals + m_text;
        }

        [[nodiscard]] std::string overlap_add(const ShaderSpec& spec)
        {
            const uint32_t local = spec.workgroup_size[0];
            const std::string& frames_name = spec.bindings[0].name;
            const std::string& taper = spec.bindings[1].name;
            const std::string& result = spec.bindings[2].name;
            const auto floor_bits = std::bit_cast<uint64_t>(1.0e-10);

            k(local);
            emit_add();
            emit_mul();
            emit_div();
            emit_less();

            const auto load_global = [this, &spec](const std::string& binding, const Id& index) {
                return load_element(spec, binding, index);
            };
            const auto mulf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_mul, a, b });
            };
            const auto addf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_add, a, b });
            };
            const auto push_constant = [this, &spec](uint32_t member) {
                const Id pointer = ins("%ppc_u32", "OpAccessChain", { "%pc", push_member(spec, member) });
                return ins("%u32", "OpLoad", { pointer });
            };

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";
            m_text += "%ola_acc = OpVariable %ola_pf_v2 Function\n";
            m_text += "%ola_norm = OpVariable %ola_pf_v2 Function\n";
            m_text += "%ola_f = OpVariable %ola_pf_u32 Function\n";

            const Id local_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%lid_var" }), "0" });
            const Id group = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%wgid_var" }), "0" });
            const Id length = push_constant(0);
            const Id stride = push_constant(1);
            const Id offset = push_constant(2);
            const Id frames = push_constant(3);
            const Id hop = push_constant(4);
            const Id samples = push_constant(5);
            const Id index = add(word("OpIMul", group, k(local)), local_id);
            const Id zero = pair(k(0), k(0));

            const Id inside = ult(index, samples);
            m_text += "OpSelectionMerge %ola_end None\n";
            m_text += "OpBranchConditional " + inside + " %ola_body %ola_end\n";
            m_text += "%ola_body = OpLabel\n";

            const Id later = add(word("OpUDiv", sub(index, length), hop), k(1));
            const Id first = sel(ult(index, length), k(0), later);
            const Id last = umin(frames, add(word("OpUDiv", index, hop), k(1)));

            m_text += "OpStore %ola_acc " + zero + "\n";
            m_text += "OpStore %ola_norm " + zero + "\n";
            m_text += "OpStore %ola_f " + first + "\n";
            m_text += "OpBranch %ola_h\n";
            m_text += "%ola_h = OpLabel\n";
            m_text += "OpLoopMerge %ola_m %ola_c None\n";
            m_text += "OpBranch %ola_t\n";
            m_text += "%ola_t = OpLabel\n";
            const Id frame = ins("%u32", "OpLoad", { "%ola_f" });
            m_text += "OpBranchConditional " + ult(frame, last) + " %ola_b %ola_m\n";
            m_text += "%ola_b = OpLabel\n";
            const Id within = sub(index, word("OpIMul", frame, hop));
            const Id element = add(add(offset, word("OpIMul", frame, stride)), within);
            const Id value = load_global(frames_name, shl(element, k(1)));
            const Id weight = load_global(taper, within);
            m_text += "OpStore %ola_acc " + addf(ins("%v2u32", "OpLoad", { "%ola_acc" }), mulf(value, weight)) + "\n";
            m_text += "OpStore %ola_norm " + addf(ins("%v2u32", "OpLoad", { "%ola_norm" }), mulf(weight, weight)) + "\n";
            m_text += "OpBranch %ola_c\n";
            m_text += "%ola_c = OpLabel\n";
            m_text += "OpStore %ola_f " + add(ins("%u32", "OpLoad", { "%ola_f" }), k(1)) + "\n";
            m_text += "OpBranch %ola_h\n";
            m_text += "%ola_m = OpLabel\n";

            const Id acc = ins("%v2u32", "OpLoad", { "%ola_acc" });
            const Id norm = ins("%v2u32", "OpLoad", { "%ola_norm" });
            const Id floor = pair(k(static_cast<uint32_t>(floor_bits & 0xFFFFFFFFU)), k(static_cast<uint32_t>(floor_bits >> 32U)));
            const Id divides = ins("%bool", "OpFunctionCall", { soft_double_less, floor, norm });
            const Id quotient = ins("%v2u32", "OpFunctionCall", { soft_double_div, acc, norm });
            const Word64 divided = unpack(quotient);
            const Word64 undivided = unpack(acc);
            const Id out = pair(sel(divides, divided.lo, undivided.lo), sel(divides, divided.hi, undivided.hi));
            store_element(spec, result, index, out);

            m_text += "OpBranch %ola_end\n";
            m_text += "%ola_end = OpLabel\n";
            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";

            std::string globals;
            globals += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%ola_pf_v2 = OpTypePointer Function %v2u32\n";
            globals += "%ola_pf_u32 = OpTypePointer Function %u32\n\n";
            return declarations() + globals + m_text;
        }

        [[nodiscard]] std::string complex_multiply_accumulate(const ShaderSpec& spec)
        {
            const uint32_t local = spec.workgroup_size[0];
            const std::string& first = spec.bindings[0].name;
            const std::string& second = spec.bindings[1].name;
            const std::string& result = spec.bindings[2].name;

            k(local);
            emit_add();
            emit_mul();

            const auto mulf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_mul, a, b });
            };
            const auto addf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_add, a, b });
            };
            const auto flip = [this](const Id& value, const Id& sign) {
                const Word64 w = unpack(value);
                return pair(w.lo, bxor(w.hi, sign));
            };
            const auto push_constant = [this, &spec](uint32_t member) {
                const Id pointer = ins("%ppc_u32", "OpAccessChain", { "%pc", push_member(spec, member) });
                return ins("%u32", "OpLoad", { pointer });
            };

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";
            m_text += "%cma_re = OpVariable %cma_pf_v2 Function\n";
            m_text += "%cma_im = OpVariable %cma_pf_v2 Function\n";
            m_text += "%cma_p = OpVariable %cma_pf_u32 Function\n";

            const Id local_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%lid_var" }), "0" });
            const Id group = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%wgid_var" }), "0" });
            const Id width = push_constant(0);
            const Id rows = push_constant(1);
            const Id terms = push_constant(2);
            const Id a_offset = push_constant(3);
            const Id a_row = push_constant(4);
            const Id a_term = push_constant(5);
            const Id b_offset = push_constant(6);
            const Id b_row = push_constant(7);
            const Id b_term = push_constant(8);
            const Id sign = shl(push_constant(9), k(31));
            const Id index = add(word("OpIMul", group, k(local)), local_id);
            const Id zero = pair(k(0), k(0));

            const Id inside = ult(index, word("OpIMul", rows, width));
            m_text += "OpSelectionMerge %cma_end None\n";
            m_text += "OpBranchConditional " + inside + " %cma_body %cma_end\n";
            m_text += "%cma_body = OpLabel\n";

            const Id row = word("OpUDiv", index, width);
            const Id column = word("OpUMod", index, width);
            const Id a_base = add(add(a_offset, word("OpIMul", row, a_row)), column);
            const Id b_base = add(add(b_offset, word("OpIMul", row, b_row)), column);

            m_text += "OpStore %cma_re " + zero + "\n";
            m_text += "OpStore %cma_im " + zero + "\n";
            m_text += "OpStore %cma_p " + k(0) + "\n";
            m_text += "OpBranch %cma_h\n";
            m_text += "%cma_h = OpLabel\n";
            m_text += "OpLoopMerge %cma_m %cma_c None\n";
            m_text += "OpBranch %cma_t\n";
            m_text += "%cma_t = OpLabel\n";
            const Id term = ins("%u32", "OpLoad", { "%cma_p" });
            m_text += "OpBranchConditional " + ult(term, terms) + " %cma_b %cma_m\n";
            m_text += "%cma_b = OpLabel\n";

            const Id a_at = shl(add(a_base, word("OpIMul", term, a_term)), k(1));
            const Id b_at = shl(add(b_base, word("OpIMul", term, b_term)), k(1));
            const Id ar = load_element(spec, first, a_at);
            const Id ai = load_element(spec, first, add(a_at, k(1)));
            const Id br = load_element(spec, second, b_at);
            const Id bi = flip(load_element(spec, second, add(b_at, k(1))), sign);
            const Id re = addf(mulf(ar, br), flip(mulf(ai, bi), k(2147483648)));
            const Id im = addf(mulf(ar, bi), mulf(ai, br));
            m_text += "OpStore %cma_re " + addf(ins("%v2u32", "OpLoad", { "%cma_re" }), re) + "\n";
            m_text += "OpStore %cma_im " + addf(ins("%v2u32", "OpLoad", { "%cma_im" }), im) + "\n";

            m_text += "OpBranch %cma_c\n";
            m_text += "%cma_c = OpLabel\n";
            m_text += "OpStore %cma_p " + add(ins("%u32", "OpLoad", { "%cma_p" }), k(1)) + "\n";
            m_text += "OpBranch %cma_h\n";
            m_text += "%cma_m = OpLabel\n";

            const Id out = shl(index, k(1));
            store_element(spec, result, out, ins("%v2u32", "OpLoad", { "%cma_re" }));
            store_element(spec, result, add(out, k(1)), ins("%v2u32", "OpLoad", { "%cma_im" }));

            m_text += "OpBranch %cma_end\n";
            m_text += "%cma_end = OpLabel\n";
            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";

            std::string globals;
            globals += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%cma_pf_v2 = OpTypePointer Function %v2u32\n";
            globals += "%cma_pf_u32 = OpTypePointer Function %u32\n\n";
            return declarations() + globals + m_text;
        }

        [[nodiscard]] std::string stockham_pass(const ShaderSpec& spec)
        {
            const uint32_t local = spec.workgroup_size[0];
            const std::string& source = spec.bindings[0].name;
            const std::string& twiddle = spec.bindings[1].name;
            const std::string& result = spec.bindings[2].name;

            k(local);
            emit_add();
            emit_mul();

            const auto mulf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_mul, a, b });
            };
            const auto addf = [this](const Id& a, const Id& b) {
                return ins("%v2u32", "OpFunctionCall", { soft_double_add, a, b });
            };
            const auto negf = [this](const Id& value) {
                const Word64 w = unpack(value);
                return pair(w.lo, bxor(w.hi, k(2147483648)));
            };
            const auto push_constant = [this, &spec](uint32_t member) {
                const Id pointer = ins("%ppc_u32", "OpAccessChain", { "%pc", push_member(spec, member) });
                return ins("%u32", "OpLoad", { pointer });
            };

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";

            const Id local_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%lid_var" }), "0" });
            const Id group = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%wgid_var" }), "0" });
            const Id half = push_constant(0);
            const Id span = push_constant(1);
            const Id index = add(word("OpIMul", group, k(local)), local_id);

            const Id inside = ult(index, half);
            m_text += "OpSelectionMerge %sp_end None\n";
            m_text += "OpBranchConditional " + inside + " %sp_body %sp_end\n";
            m_text += "%sp_body = OpLabel\n";

            const Id within = band(index, sub(span, k(1)));
            const Id turn = word("OpIMul", within, word("OpUDiv", half, span));
            const Id low_at = shl(index, k(1));
            const Id high_at = shl(add(index, half), k(1));
            const Id turn_at = shl(turn, k(1));
            const Id ar = load_element(spec, source, low_at);
            const Id ai = load_element(spec, source, add(low_at, k(1)));
            const Id br = load_element(spec, source, high_at);
            const Id bi = load_element(spec, source, add(high_at, k(1)));
            const Id wr = load_element(spec, twiddle, turn_at);
            const Id wi = load_element(spec, twiddle, add(turn_at, k(1)));
            const Id tr = addf(mulf(br, wr), negf(mulf(bi, wi)));
            const Id ti = addf(mulf(br, wi), mulf(bi, wr));

            const Id first = sub(shl(index, k(1)), within);
            const Id upper = shl(first, k(1));
            const Id lower = shl(add(first, span), k(1));
            store_element(spec, result, upper, addf(ar, tr));
            store_element(spec, result, add(upper, k(1)), addf(ai, ti));
            store_element(spec, result, lower, addf(ar, negf(tr)));
            store_element(spec, result, add(lower, k(1)), addf(ai, negf(ti)));

            m_text += "OpBranch %sp_end\n";
            m_text += "%sp_end = OpLabel\n";
            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";

            std::string globals;
            globals += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n\n";
            return declarations() + globals + m_text;
        }

        [[nodiscard]] std::string segmented_argmax(const ShaderSpec& spec)
        {
            const uint32_t local = spec.workgroup_size[0];
            const std::string& values = spec.bindings[0].name;
            const std::string& result = spec.bindings[1].name;

            k(local);

            const auto load_global = [this, &spec](const std::string& binding, const Id& index) {
                return load_element(spec, binding, index);
            };
            const auto store_global = [this, &spec](const std::string& binding, const Id& index, const Id& value) {
                store_element(spec, binding, index, value);
            };
            const auto load_value = [this](const Id& index) {
                const Id pointer = ins("%am_p_sh_v2", "OpAccessChain", { "%am_shared_v", index });
                return ins("%v2u32", "OpLoad", { pointer });
            };
            const auto store_value = [this](const Id& index, const Id& value) {
                const Id pointer = ins("%am_p_sh_v2", "OpAccessChain", { "%am_shared_v", index });
                m_text += "OpStore " + pointer + " " + value + "\n";
            };
            const auto load_at = [this](const Id& index) {
                const Id pointer = ins("%am_p_sh_u32", "OpAccessChain", { "%am_shared_i", index });
                return ins("%u32", "OpLoad", { pointer });
            };
            const auto store_at = [this](const Id& index, const Id& value) {
                const Id pointer = ins("%am_p_sh_u32", "OpAccessChain", { "%am_shared_i", index });
                m_text += "OpStore " + pointer + " " + value + "\n";
            };
            const auto push_constant = [this, &spec](uint32_t member) {
                const Id pointer = ins("%ppc_u32", "OpAccessChain", { "%pc", push_member(spec, member) });
                return ins("%u32", "OpLoad", { pointer });
            };
            const auto barrier = [this] {
                m_text += "OpControlBarrier " + k(2) + " " + k(2) + " " + k(264) + "\n";
            };
            const auto choose = [this](const Id& condition, const Id& a, const Id& b) {
                const Word64 wa = unpack(a);
                const Word64 wb = unpack(b);
                return pair(sel(condition, wa.lo, wb.lo), sel(condition, wa.hi, wb.hi));
            };

            m_text += "%main = OpFunction %void None %voidfn\n";
            m_text += "%entry = OpLabel\n";
            m_text += "%am_best = OpVariable %am_pf_v2 Function\n";
            m_text += "%am_at = OpVariable %am_pf_u32 Function\n";
            m_text += "%am_k = OpVariable %am_pf_u32 Function\n";

            const Id local_id = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%lid_var" }), "0" });
            const Id segment = ins("%u32", "OpCompositeExtract", { ins("%v3u32", "OpLoad", { "%wgid_var" }), "0" });
            const Id length = push_constant(0);
            const Id stride = push_constant(1);
            const Id offset = push_constant(2);
            const Id base = add(offset, word("OpIMul", segment, stride));

            m_text += "OpStore %am_best " + pair(k(0), k(2146959360)) + "\n";
            m_text += "OpStore %am_at " + k(4294967295) + "\n";
            m_text += "OpStore %am_k " + local_id + "\n";
            m_text += "OpBranch %am_h\n";
            m_text += "%am_h = OpLabel\n";
            m_text += "OpLoopMerge %am_m %am_c None\n";
            m_text += "OpBranch %am_t\n";
            m_text += "%am_t = OpLabel\n";
            const Id index = ins("%u32", "OpLoad", { "%am_k" });
            const Id more = ult(index, length);
            m_text += "OpBranchConditional " + more + " %am_b %am_m\n";
            m_text += "%am_b = OpLabel\n";
            const Id element = load_global(values, add(base, index));
            const Id current = ins("%v2u32", "OpLoad", { "%am_best" });
            const Id take = ult64(argmax_key(unpack(current)), argmax_key(unpack(element)));
            m_text += "OpStore %am_best " + choose(take, element, current) + "\n";
            m_text += "OpStore %am_at " + sel(take, index, ins("%u32", "OpLoad", { "%am_at" })) + "\n";
            m_text += "OpBranch %am_c\n";
            m_text += "%am_c = OpLabel\n";
            const Id next = add(ins("%u32", "OpLoad", { "%am_k" }), k(local));
            m_text += "OpStore %am_k " + next + "\n";
            m_text += "OpBranch %am_h\n";
            m_text += "%am_m = OpLabel\n";

            store_value(local_id, ins("%v2u32", "OpLoad", { "%am_best" }));
            store_at(local_id, ins("%u32", "OpLoad", { "%am_at" }));
            barrier();

            uint32_t counter = 0;
            for (uint32_t span = local / 2; span >= 1; span /= 2) {
                const std::string tag = std::to_string(counter++);
                const Id active = ult(local_id, k(span));
                m_text += "OpSelectionMerge %am_sm" + tag + " None\n";
                m_text += "OpBranchConditional " + active + " %am_sw" + tag + " %am_sm" + tag + "\n";
                m_text += "%am_sw" + tag + " = OpLabel\n";
                const Id partner_slot = add(local_id, k(span));
                const Id own = load_value(local_id);
                const Id other = load_value(partner_slot);
                const Id own_at = load_at(local_id);
                const Id other_at = load_at(partner_slot);
                const Word64 own_key = argmax_key(unpack(own));
                const Word64 other_key = argmax_key(unpack(other));
                const Id tied = land(eq(own_key.hi, other_key.hi), eq(own_key.lo, other_key.lo));
                const Id replace = lor(ult64(own_key, other_key), land(tied, ult(other_at, own_at)));
                store_value(local_id, choose(replace, other, own));
                store_at(local_id, sel(replace, other_at, own_at));
                m_text += "OpBranch %am_sm" + tag + "\n";
                m_text += "%am_sm" + tag + " = OpLabel\n";
                barrier();
            }

            const Id first = eq(local_id, k(0));
            m_text += "OpSelectionMerge %am_wm None\n";
            m_text += "OpBranchConditional " + first + " %am_ww %am_wm\n";
            m_text += "%am_ww = OpLabel\n";
            const Id slot = shl(segment, k(1));
            store_global(result, slot, load_value(k(0)));
            store_global(result, add(slot, k(1)), pair(load_at(k(0)), k(0)));
            m_text += "OpBranch %am_wm\n";
            m_text += "%am_wm = OpLabel\n";
            m_text += "OpReturn\n";
            m_text += "OpFunctionEnd\n";

            std::string globals;
            globals += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n";
            globals += "%am_arr_v = OpTypeArray %v2u32 %sd_k" + std::to_string(local) + "\n";
            globals += "%am_arr_i = OpTypeArray %u32 %sd_k" + std::to_string(local) + "\n";
            globals += "%am_p_arr_v = OpTypePointer Workgroup %am_arr_v\n";
            globals += "%am_p_arr_i = OpTypePointer Workgroup %am_arr_i\n";
            globals += "%am_shared_v = OpVariable %am_p_arr_v Workgroup\n";
            globals += "%am_shared_i = OpVariable %am_p_arr_i Workgroup\n";
            globals += "%am_p_sh_v2 = OpTypePointer Workgroup %v2u32\n";
            globals += "%am_p_sh_u32 = OpTypePointer Workgroup %u32\n";
            globals += "%am_pf_v2 = OpTypePointer Function %v2u32\n";
            globals += "%am_pf_u32 = OpTypePointer Function %u32\n";
            globals += "\n";
            return declarations() + globals + m_text;
        }

    private:
        std::string m_text;
        std::set<uint32_t> m_constants;
        uint32_t m_next { 0 };

        [[nodiscard]] static size_t binding_of(const ShaderSpec& spec, const std::string& name)
        {
            const auto found = std::ranges::find(spec.bindings, name, &BindingSlot::name);
            return static_cast<size_t>(found - spec.bindings.begin());
        }

        /** Index of a declared push constant field in the block, past the addresses of an addressed spec. */
        Id push_member(const ShaderSpec& spec, uint32_t member)
        {
            return k(spec.addressed ? static_cast<uint32_t>(spec.bindings.size()) + member : member);
        }

        /** Pointer to one element of a binding, through its descriptor or its device address. */
        Id element_pointer(const ShaderSpec& spec, const std::string& name, const Id& index)
        {
            if (!spec.addressed) {
                return ins("%pelem_" + name, "OpAccessChain", { "%buf_" + name, "%c0u", index });
            }
            const size_t slot = binding_of(spec, name);
            const bool single = spec.bindings[slot].format == Kakshya::GpuDataFormat::FLOAT32;
            const uint32_t shift = single ? 2 : 3;
            const Id source = ins("%ppc_v2u32", "OpAccessChain", { "%pc", k(static_cast<uint32_t>(slot)) });
            const Word64 base = unpack(ins("%v2u32", "OpLoad", { source }));
            const Word64 address = add64(base, Word64 { shl(index, k(shift)), shr(index, k(32 - shift)) });
            return ins(single ? "%pa_f32" : "%pa_v2u32", "OpBitcast", { pair(address.lo, address.hi) });
        }

        Id load_element(const ShaderSpec& spec, const std::string& name, const Id& index)
        {
            const Id pointer = element_pointer(spec, name, index);
            return spec.addressed
                ? ins("%v2u32", "OpLoad", { pointer, "Aligned", "8" })
                : ins("%v2u32", "OpLoad", { pointer });
        }

        void store_element(const ShaderSpec& spec, const std::string& name, const Id& index, const Id& value)
        {
            const Id pointer = element_pointer(spec, name, index);
            m_text += "OpStore " + pointer + " " + value;
            if (spec.addressed) {
                const bool single = spec.bindings[binding_of(spec, name)].format == Kakshya::GpuDataFormat::FLOAT32;
                m_text += single ? " Aligned 4" : " Aligned 8";
            }
            m_text += "\n";
        }

        [[nodiscard]] std::string declarations() const
        {
            std::string out;
            out += "%sd_pair = OpTypeStruct %u32 %u32\n";
            out += "%sd_fn_bin = OpTypeFunction %v2u32 %v2u32 %v2u32\n";
            out += "%sd_fn_less = OpTypeFunction %bool %v2u32 %v2u32\n";
            out += "%sd_fn_tof32 = OpTypeFunction %u32 %v2u32 %v2u32\n";
            for (const uint32_t value : m_constants) {
                out += "%sd_k" + std::to_string(value) + " = OpConstant %u32 " + std::to_string(value) + "\n";
            }
            return out;
        }

        Id k(uint32_t value)
        {
            m_constants.insert(value);
            return "%sd_k" + std::to_string(value);
        }

        Id ins(std::string_view type, std::string_view opcode, std::initializer_list<std::string_view> args)
        {
            Id id = "%sd" + std::to_string(m_next++);
            m_text += id + " = " + std::string(opcode) + " " + std::string(type);
            for (const auto& arg : args) {
                m_text += ' ';
                m_text += arg;
            }
            m_text += '\n';
            return id;
        }

        Id word(std::string_view opcode, const Id& a, const Id& b) { return ins("%u32", opcode, { a, b }); }
        Id test(std::string_view opcode, const Id& a, const Id& b) { return ins("%bool", opcode, { a, b }); }

        Id add(const Id& a, const Id& b) { return word("OpIAdd", a, b); }
        Id sub(const Id& a, const Id& b) { return word("OpISub", a, b); }
        Id band(const Id& a, const Id& b) { return word("OpBitwiseAnd", a, b); }
        Id bor(const Id& a, const Id& b) { return word("OpBitwiseOr", a, b); }
        Id bxor(const Id& a, const Id& b) { return word("OpBitwiseXor", a, b); }
        Id bnot(const Id& a) { return ins("%u32", "OpNot", { a }); }
        Id shl(const Id& a, const Id& n) { return word("OpShiftLeftLogical", a, n); }
        Id shr(const Id& a, const Id& n) { return word("OpShiftRightLogical", a, n); }
        Id umin(const Id& a, const Id& b) { return ins("%u32", "OpExtInst", { "%glsl", "UMin", a, b }); }
        Id umax(const Id& a, const Id& b) { return ins("%u32", "OpExtInst", { "%glsl", "UMax", a, b }); }
        Id msb(const Id& a) { return ins("%u32", "OpExtInst", { "%glsl", "FindUMsb", a }); }

        Id eq(const Id& a, const Id& b) { return test("OpIEqual", a, b); }
        Id ne(const Id& a, const Id& b) { return test("OpINotEqual", a, b); }
        Id ult(const Id& a, const Id& b) { return test("OpULessThan", a, b); }
        Id uge(const Id& a, const Id& b) { return test("OpUGreaterThanEqual", a, b); }
        Id sle(const Id& a, const Id& b) { return test("OpSLessThanEqual", a, b); }
        Id sge(const Id& a, const Id& b) { return test("OpSGreaterThanEqual", a, b); }
        Id land(const Id& a, const Id& b) { return test("OpLogicalAnd", a, b); }
        Id lor(const Id& a, const Id& b) { return test("OpLogicalOr", a, b); }

        Id sel(const Id& c, const Id& a, const Id& b) { return ins("%u32", "OpSelect", { c, a, b }); }
        Id bsel(const Id& c, const Id& a, const Id& b) { return ins("%bool", "OpSelect", { c, a, b }); }

        Id pair(const Id& lo, const Id& hi) { return ins("%v2u32", "OpCompositeConstruct", { lo, hi }); }

        Word64 unpack(const Id& v)
        {
            return { ins("%u32", "OpCompositeExtract", { v, "0" }), ins("%u32", "OpCompositeExtract", { v, "1" }) };
        }

        Word64 select64(const Id& c, const Word64& a, const Word64& b)
        {
            return { sel(c, a.lo, b.lo), sel(c, a.hi, b.hi) };
        }

        Id shl_safe(const Id& a, const Id& n)
        {
            return sel(ult(n, k(32)), shl(a, umin(n, k(31))), k(0));
        }

        Id shr_safe(const Id& a, const Id& n)
        {
            return sel(ult(n, k(32)), shr(a, umin(n, k(31))), k(0));
        }

        Word64 shl64(const Word64& w, const Id& n)
        {
            const Id narrow_hi = bor(shl_safe(w.hi, n), shr_safe(w.lo, sub(k(32), n)));
            const Id narrow_lo = shl_safe(w.lo, n);
            const Id wide_hi = shl_safe(w.lo, sub(n, k(32)));
            const Id wide = uge(n, k(32));
            return { sel(wide, k(0), narrow_lo), sel(wide, wide_hi, narrow_hi) };
        }

        Word64 shr64(const Word64& w, const Id& n)
        {
            const Id narrow_lo = bor(shr_safe(w.lo, n), shl_safe(w.hi, sub(k(32), n)));
            const Id narrow_hi = shr_safe(w.hi, n);
            const Id wide_lo = shr_safe(w.hi, sub(n, k(32)));
            const Id wide = uge(n, k(32));
            return { sel(wide, wide_lo, narrow_lo), sel(wide, k(0), narrow_hi) };
        }

        Shifted shr64_sticky(const Word64& w, const Id& n)
        {
            Word64 value = shr64(w, n);
            const Word64 lost = shl64(w, sub(k(64), umin(n, k(64))));
            return { std::move(value), lor(ne(lost.lo, k(0)), ne(lost.hi, k(0))) };
        }

        Word64 add64(const Word64& a, const Word64& b)
        {
            const Id lo = add(a.lo, b.lo);
#if defined(MAYAFLUX_PLATFORM_MACOS)
            const Id carry = sel(ult(lo, a.lo), k(1), k(0));
#else
            const Id carry = shr(bor(band(a.lo, b.lo), band(bor(a.lo, b.lo), bnot(lo))), k(31));
#endif
            return { lo, add(add(a.hi, b.hi), carry) };
        }

        Word64 sub64(const Word64& a, const Word64& b)
        {
            const Id lo = sub(a.lo, b.lo);
            const Id borrow = sel(ult(a.lo, b.lo), k(1), k(0));
            return { lo, sub(sub(a.hi, b.hi), borrow) };
        }

        Id ult64(const Word64& a, const Word64& b)
        {
            return lor(ult(a.hi, b.hi), land(eq(a.hi, b.hi), ult(a.lo, b.lo)));
        }

        Id lnot(const Id& a) { return ins("%bool", "OpLogicalNot", { a }); }

        Word64 shl1(const Word64& w)
        {
            return { shl(w.lo, k(1)), bor(shl(w.hi, k(1)), shr(w.lo, k(31))) };
        }

        Id nonzero64(const Word64& w) { return lor(ne(w.lo, k(0)), ne(w.hi, k(0))); }

        Id msb64(const Word64& w)
        {
            return sel(ne(w.hi, k(0)), add(k(32), msb(w.hi)), msb(w.lo));
        }

        Word64 mul32(const Id& a, const Id& b)
        {
            const Id product = ins("%sd_pair", "OpUMulExtended", { a, b });
            return { ins("%u32", "OpCompositeExtract", { product, "0" }), ins("%u32", "OpCompositeExtract", { product, "1" }) };
        }

        void begin(std::string_view name, std::string_view result, std::string_view function_type)
        {
            const std::string base = "%sd_f64_" + std::string(name);
            m_text += base + " = OpFunction " + std::string(result) + " None " + std::string(function_type) + "\n";
            m_text += base + "_a = OpFunctionParameter %v2u32\n";
            m_text += base + "_b = OpFunctionParameter %v2u32\n";
            m_text += base + "_entry = OpLabel\n";
        }

        void end(const Id& value)
        {
            m_text += "OpReturnValue " + value + "\n";
            m_text += "OpFunctionEnd\n\n";
        }

        Id round_pack(const Id& sign, const Id& e, const Word64& m, const Id& sticky)
        {
            const Id subnormal = sle(e, k(0));
            const Shifted down = shr64_sticky(m, sub(k(1), e));
            const Word64 m1 = select64(subnormal, down.value, m);
            const Id st1 = bsel(subnormal, lor(sticky, down.sticky), sticky);
            const Id e1 = sel(subnormal, k(1), e);

            const Id half = ne(band(m1.lo, k(512)), k(0));
            const Id below = lor(ne(band(m1.lo, k(511)), k(0)), st1);
            const Id odd = ne(band(m1.lo, k(1024)), k(0));
            const Id up = land(half, lor(below, odd));
            const Word64 m2 = add64(m1, Word64 { sel(up, k(1024), k(0)), k(0) });

            const Id mant_lo = bor(shr(m2.lo, k(10)), shl(m2.hi, k(22)));
            const Id mant_hi = shr(m2.hi, k(10));
            const Id grew = ne(band(mant_hi, k(2097152)), k(0));
            const Id lo2 = sel(grew, bor(shr(mant_lo, k(1)), shl(mant_hi, k(31))), mant_lo);
            const Id hi2 = sel(grew, shr(mant_hi, k(1)), mant_hi);
            const Id e2 = sel(grew, add(e1, k(1)), e1);

            const Id hidden = ne(band(hi2, k(1048576)), k(0));
            const Id field = sel(hidden, e2, k(0));
            const Id overflow = sge(e2, k(2047));
            const Id hi_norm = bor(bor(sign, shl(field, k(20))), band(hi2, k(1048575)));
            const Id hi_out = sel(overflow, bor(sign, k(2146435072)), hi_norm);
            const Id lo_out = sel(overflow, k(0), lo2);
            return pair(lo_out, hi_out);
        }

        void emit_add()
        {
            begin("add", "%v2u32", "%sd_fn_bin");
            const Word64 wa = unpack("%sd_f64_add_a");
            const Word64 wb = unpack("%sd_f64_add_b");

            const Id ea_raw = band(shr(wa.hi, k(20)), k(2047));
            const Id eb_raw = band(shr(wb.hi, k(20)), k(2047));
            const Id fa = bor(band(wa.hi, k(1048575)), wa.lo);
            const Id fb = bor(band(wb.hi, k(1048575)), wb.lo);
            const Id a_max = eq(ea_raw, k(2047));
            const Id b_max = eq(eb_raw, k(2047));
            const Id a_nan = land(a_max, ne(fa, k(0)));
            const Id b_nan = land(b_max, ne(fb, k(0)));
            const Id a_inf = land(a_max, eq(fa, k(0)));
            const Id b_inf = land(b_max, eq(fb, k(0)));
            const Id sa = band(wa.hi, k(2147483648));
            const Id sb = band(wb.hi, k(2147483648));
            const Id invalid = lor(lor(a_nan, b_nan), land(land(a_inf, b_inf), ne(sa, sb)));
            const Id special = lor(a_max, b_max);
            const Id inf_lo = sel(a_inf, wa.lo, wb.lo);
            const Id inf_hi = sel(a_inf, wa.hi, wb.hi);
            const Id special_lo = sel(invalid, k(0), inf_lo);
            const Id special_hi = sel(invalid, k(2146959360), inf_hi);

            const Word64 mag_a { wa.lo, band(wa.hi, k(2147483647)) };
            const Word64 mag_b { wb.lo, band(wb.hi, k(2147483647)) };
            const Id a_smaller = ult64(mag_a, mag_b);
            const Word64 x { sel(a_smaller, wb.lo, wa.lo), sel(a_smaller, wb.hi, wa.hi) };
            const Word64 y { sel(a_smaller, wa.lo, wb.lo), sel(a_smaller, wa.hi, wb.hi) };
            const Id sx = band(x.hi, k(2147483648));
            const Id sy = band(y.hi, k(2147483648));
            const Id ex_raw = band(shr(x.hi, k(20)), k(2047));
            const Id ey_raw = band(shr(y.hi, k(20)), k(2047));
            const Id ex = umax(ex_raw, k(1));
            const Id ey = umax(ey_raw, k(1));
            const Word64 mx_raw { x.lo, bor(band(x.hi, k(1048575)), sel(ne(ex_raw, k(0)), k(1048576), k(0))) };
            const Word64 my_raw { y.lo, bor(band(y.hi, k(1048575)), sel(ne(ey_raw, k(0)), k(1048576), k(0))) };
            const Word64 mx = shl64(mx_raw, k(10));
            const Word64 my_full = shl64(my_raw, k(10));
            const Shifted aligned = shr64_sticky(my_full, sub(ex, ey));

            const Id same = eq(sx, sy);
            const Word64 sum = add64(mx, aligned.value);
            const Word64 diff = sub64(sub64(mx, aligned.value), Word64 { sel(aligned.sticky, k(1), k(0)), k(0) });
            const Word64 m = select64(same, sum, diff);
            const Id is_zero = land(eq(m.lo, k(0)), eq(m.hi, k(0)));
            const Id zero_sign = sel(same, sx, k(0));

            const Id p = msb64(m);
            const Id carried = eq(p, k(63));
            const Shifted halved = shr64_sticky(m, k(1));
            const Id left = sel(ult(p, k(62)), umin(sub(k(62), p), sub(ex, k(1))), k(0));
            const Word64 lifted = shl64(m, left);
            const Word64 norm = select64(carried, halved.value, lifted);
            const Id e = sel(carried, add(ex, k(1)), sub(ex, left));
            const Id sticky = bsel(carried, lor(aligned.sticky, halved.sticky), aligned.sticky);
            const Word64 packed = unpack(round_pack(sx, e, norm, sticky));

            const Id finite_lo = sel(is_zero, k(0), packed.lo);
            const Id finite_hi = sel(is_zero, zero_sign, packed.hi);
            end(pair(sel(special, special_lo, finite_lo), sel(special, special_hi, finite_hi)));
        }

        struct Unpacked {
            Word64 mant;
            Id exp;
            Id is_zero;
            Id is_inf;
            Id is_nan;
        };

        Unpacked unpack_normalised(const Word64& w)
        {
            const Id e_raw = band(shr(w.hi, k(20)), k(2047));
            const Id frac = bor(band(w.hi, k(1048575)), w.lo);
            const Id max_exp = eq(e_raw, k(2047));
            const Word64 mant { w.lo, bor(band(w.hi, k(1048575)), sel(ne(e_raw, k(0)), k(1048576), k(0))) };
            const Id lead = sub(k(52), msb64(mant));
            Word64 normalised = shl64(mant, lead);
            Id exponent = sub(umax(e_raw, k(1)), lead);
            Id zero = land(eq(e_raw, k(0)), eq(frac, k(0)));
            Id inf = land(max_exp, eq(frac, k(0)));
            Id nan = land(max_exp, ne(frac, k(0)));
            return Unpacked {
                .mant = std::move(normalised),
                .exp = std::move(exponent),
                .is_zero = std::move(zero),
                .is_inf = std::move(inf),
                .is_nan = std::move(nan)
            };
        }

        void emit_mul()
        {
            begin("mul", "%v2u32", "%sd_fn_bin");
            const Word64 wa = unpack("%sd_f64_mul_a");
            const Word64 wb = unpack("%sd_f64_mul_b");
            const Unpacked a = unpack_normalised(wa);
            const Unpacked b = unpack_normalised(wb);

            const Id sign = band(bxor(wa.hi, wb.hi), k(2147483648));
            const Id invalid = lor(lor(a.is_nan, b.is_nan), lor(land(a.is_inf, b.is_zero), land(b.is_inf, a.is_zero)));
            const Id inf = lor(a.is_inf, b.is_inf);
            const Id zero = lor(a.is_zero, b.is_zero);

            const Word64 p0 = mul32(a.mant.lo, b.mant.lo);
            const Word64 p1 = mul32(a.mant.hi, b.mant.lo);
            const Word64 p2 = mul32(a.mant.lo, b.mant.hi);
            const Word64 p3 = mul32(a.mant.hi, b.mant.hi);
            const Word64 cross = add64(p1, p2);
            const Word64 middle = add64(Word64 { p0.hi, k(0) }, Word64 { cross.lo, k(0) });
            const Word64 upper = add64(add64(p3, Word64 { cross.hi, k(0) }), Word64 { middle.hi, k(0) });
            const Id r0 = p0.lo;
            const Id r1 = middle.lo;
            const Id r2 = upper.lo;
            const Id r3 = upper.hi;

            const Id big = ne(band(shr(r3, k(9)), k(1)), k(0));
            const Word64 m42 { bor(shr(r1, k(10)), shl(r2, k(22))), bor(shr(r2, k(10)), shl(r3, k(22))) };
            const Word64 m43 { bor(shr(r1, k(11)), shl(r2, k(21))), bor(shr(r2, k(11)), shl(r3, k(21))) };
            const Id st42 = lor(ne(r0, k(0)), ne(band(r1, k(1023)), k(0)));
            const Id st43 = lor(ne(r0, k(0)), ne(band(r1, k(2047)), k(0)));
            const Word64 m = select64(big, m43, m42);
            const Id sticky = bsel(big, st43, st42);
            const Id e = add(sub(add(a.exp, b.exp), k(1023)), sel(big, k(1), k(0)));
            const Word64 packed = unpack(round_pack(sign, e, m, sticky));

            const Id inf_hi = bor(sign, k(2146435072));
            const Id lo = sel(lor(invalid, lor(inf, zero)), k(0), packed.lo);
            const Id hi = sel(invalid, k(2146959360), sel(inf, inf_hi, sel(zero, sign, packed.hi)));
            end(pair(lo, hi));
        }

        void emit_div()
        {
            begin("div", "%v2u32", "%sd_fn_bin");
            const Word64 wa = unpack("%sd_f64_div_a");
            const Word64 wb = unpack("%sd_f64_div_b");
            const Unpacked a = unpack_normalised(wa);
            const Unpacked b = unpack_normalised(wb);

            const Id sign = band(bxor(wa.hi, wb.hi), k(2147483648));
            const Id invalid = lor(lor(a.is_nan, b.is_nan), lor(land(a.is_zero, b.is_zero), land(a.is_inf, b.is_inf)));
            const Id inf = lor(a.is_inf, b.is_zero);
            const Id zero = lor(a.is_zero, b.is_inf);

            Word64 remainder = a.mant;
            Word64 quotient { k(0), k(0) };
            for (uint32_t step = 0; step < 63; ++step) {
                const Id fits = lnot(ult64(remainder, b.mant));
                const Word64 reduced = select64(fits, sub64(remainder, b.mant), remainder);
                const Word64 shifted = shl1(quotient);
                quotient = Word64 { bor(shifted.lo, sel(fits, k(1), k(0))), shifted.hi };
                remainder = shl1(reduced);
            }

            const Id whole = ne(band(quotient.hi, k(1073741824)), k(0));
            const Word64 m = select64(whole, quotient, shl1(quotient));
            const Id base = sub(add(a.exp, k(1023)), b.exp);
            const Id e = sel(whole, base, sub(base, k(1)));
            const Word64 packed = unpack(round_pack(sign, e, m, nonzero64(remainder)));

            const Id inf_hi = bor(sign, k(2146435072));
            const Id lo = sel(lor(invalid, lor(inf, zero)), k(0), packed.lo);
            const Id hi = sel(invalid, k(2146959360), sel(inf, inf_hi, sel(zero, sign, packed.hi)));
            end(pair(lo, hi));
        }

        Id pair_bits(const Word64& w, uint32_t position)
        {
            if (position >= 32) {
                return band(shr(w.hi, k(position - 32)), k(3));
            }
            return band(shr(w.lo, k(position)), k(3));
        }

        void emit_sqrt()
        {
            begin("sqrt", "%v2u32", "%sd_fn_bin");
            const Word64 wa = unpack("%sd_f64_sqrt_a");
            const Unpacked a = unpack_normalised(wa);

            const Id negative = ne(band(wa.hi, k(2147483648)), k(0));
            const Id invalid = lor(a.is_nan, land(negative, lnot(a.is_zero)));
            const Id passes = lor(a.is_zero, a.is_inf);

            const Id odd_exponent = eq(band(a.exp, k(1)), k(0));
            const Word64 radicand = select64(odd_exponent, shl1(a.mant), a.mant);

            Word64 root { k(0), k(0) };
            Word64 remainder { k(0), k(0) };
            for (uint32_t step = 0; step < 56; ++step) {
                const Id incoming = step < 27 ? pair_bits(radicand, 52 - 2 * step) : k(0);
                const Word64 widened = shl1(shl1(remainder));
                const Word64 brought { bor(widened.lo, incoming), widened.hi };
                const Word64 doubled = shl1(shl1(root));
                const Word64 trial { bor(doubled.lo, k(1)), doubled.hi };
                const Id fits = lnot(ult64(brought, trial));
                remainder = select64(fits, sub64(brought, trial), brought);
                const Word64 grown = shl1(root);
                root = Word64 { bor(grown.lo, sel(fits, k(1), k(0))), grown.hi };
            }

            Word64 m = root;
            for (uint32_t i = 0; i < 7; ++i) {
                m = shl1(m);
            }
            const Id parity = sel(odd_exponent, k(1), k(0));
            const Id e = shr(sub(add(a.exp, k(1023)), parity), k(1));
            const Word64 packed = unpack(round_pack(k(0), e, m, nonzero64(remainder)));

            const Id lo = sel(invalid, k(0), sel(passes, wa.lo, packed.lo));
            const Id hi = sel(invalid, k(2146959360), sel(passes, wa.hi, packed.hi));
            end(pair(lo, hi));
        }

        void emit_to_float32()
        {
            begin("to_f32", "%u32", "%sd_fn_tof32");
            const Word64 w = unpack("%sd_f64_to_f32_a");

            const Id sign = band(w.hi, k(2147483648));
            const Id e = band(shr(w.hi, k(20)), k(2047));
            const Id fraction_hi = band(w.hi, k(1048575));
            const Id max_exp = eq(e, k(2047));
            const Id is_nan = land(max_exp, ne(bor(fraction_hi, w.lo), k(0)));
            const Id tiny = eq(e, k(0));

            const Word64 full { w.lo, bor(fraction_hi, k(1048576)) };
            const Id normal = uge(e, k(897));
            const Id drop = sel(normal, k(29), sub(k(926), e));
            const Shifted shifted = shr64_sticky(full, umin(sub(drop, k(1)), k(60)));
            const Id guard = band(shifted.value.lo, k(1));
            const Id quotient = shr(shifted.value.lo, k(1));
            const Id up = land(ne(guard, k(0)), lor(shifted.sticky, ne(band(quotient, k(1)), k(0))));
            const Id rounded = add(quotient, sel(up, k(1), k(0)));
            const Id base = sel(normal, shl(sub(e, k(897)), k(23)), k(0));
            const Id bits = add(base, rounded);

            const Id overflow = lor(uge(e, k(1151)), uge(bits, k(2139095040)));
            const Id finite = sel(tiny, k(0), sel(overflow, k(2139095040), bits));
            const Id special = sel(is_nan, k(2143289344), k(2139095040));
            end(bor(sign, sel(max_exp, special, finite)));
        }

        Word64 order_key(const Word64& w)
        {
            const Id max_exp = eq(band(shr(w.hi, k(20)), k(2047)), k(2047));
            const Id is_nan = land(max_exp, ne(bor(band(w.hi, k(1048575)), w.lo), k(0)));
            const Id is_zero = eq(bor(shl(w.hi, k(1)), w.lo), k(0));
            const Id hi = sel(is_zero, k(0), w.hi);
            const Id lo = sel(is_zero, k(0), w.lo);
            const Id negative = ne(band(hi, k(2147483648)), k(0));
            const Id key_lo = sel(negative, bnot(lo), lo);
            const Id key_hi = sel(negative, bnot(hi), bor(hi, k(2147483648)));
            return { sel(is_nan, k(4294967295), key_lo), sel(is_nan, k(4294967295), key_hi) };
        }

        Word64 argmax_key(const Word64& w)
        {
            const Id max_exp = eq(band(shr(w.hi, k(20)), k(2047)), k(2047));
            const Id is_nan = land(max_exp, ne(bor(band(w.hi, k(1048575)), w.lo), k(0)));
            const Word64 key = order_key(w);
            return { sel(is_nan, k(0), key.lo), sel(is_nan, k(0), key.hi) };
        }

        void emit_less()
        {
            begin("less", "%bool", "%sd_fn_less");
            const Word64 ka = order_key(unpack("%sd_f64_less_a"));
            const Word64 kb = order_key(unpack("%sd_f64_less_b"));
            end(ult64(ka, kb));
        }
    };

} // namespace

SoftDoubleModule emit_soft_double(const SoftDoubleUse& use)
{
    Builder builder;
    return builder.finish(use);
}

std::string emit_fft(const ShaderSpec& spec)
{
    const uint32_t points = spec.points;
    const uint32_t local = spec.workgroup_size[0];
    const bool projecting = spec.spectrum == SpectrumOutput::Projection;
    const bool shaped = spec.bindings.size() == (projecting ? 5U : 4U) && spec.pc_fields.size() == 5
        && (!projecting || spec.descriptors >= 1)
        && std::ranges::all_of(spec.bindings, [](const BindingSlot& b) {
               return b.format == Kakshya::GpuDataFormat::VEC2_U32;
           })
        && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
               return f.format == Kakshya::GpuDataFormat::UINT32;
           });
    const bool sized = points >= 2 && points <= 2048 && (points & (points - 1)) == 0
        && local >= 1 && local <= points / 2 && (local & (local - 1)) == 0;
    if (!shaped || !sized) {
        return {};
    }

    Builder builder;
    return builder.fft(spec);
}

std::string emit_lagged_pair(const ShaderSpec& spec)
{
    const uint32_t local = spec.workgroup_size[0];
    const bool shaped = spec.bindings.size() == 2 && spec.pc_fields.size() == 7
        && std::ranges::all_of(spec.bindings, [](const BindingSlot& b) {
               return b.format == Kakshya::GpuDataFormat::VEC2_U32;
           })
        && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
               return f.format == Kakshya::GpuDataFormat::UINT32;
           });
    const bool sized = local >= 2 && local <= 1024 && (local & (local - 1)) == 0;
    if (!shaped || !sized) {
        return {};
    }

    Builder builder;
    return builder.lagged_pair(spec);
}

std::string emit_overlap_add(const ShaderSpec& spec)
{
    const uint32_t local = spec.workgroup_size[0];
    const bool shaped = spec.bindings.size() == 3 && spec.pc_fields.size() == 6
        && std::ranges::all_of(spec.bindings, [](const BindingSlot& b) {
               return b.format == Kakshya::GpuDataFormat::VEC2_U32;
           })
        && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
               return f.format == Kakshya::GpuDataFormat::UINT32;
           });
    const bool sized = local >= 1 && local <= 1024;
    if (!shaped || !sized) {
        return {};
    }

    Builder builder;
    return builder.overlap_add(spec);
}

std::string emit_complex_multiply_accumulate(const ShaderSpec& spec)
{
    const uint32_t local = spec.workgroup_size[0];
    const bool shaped = spec.bindings.size() == 3 && spec.pc_fields.size() == 10
        && std::ranges::all_of(spec.bindings, [](const BindingSlot& b) {
               return b.format == Kakshya::GpuDataFormat::VEC2_U32;
           })
        && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
               return f.format == Kakshya::GpuDataFormat::UINT32;
           });
    const bool sized = local >= 1 && local <= 1024;
    if (!shaped || !sized) {
        return {};
    }

    Builder builder;
    return builder.complex_multiply_accumulate(spec);
}

std::string emit_stockham_pass(const ShaderSpec& spec)
{
    const uint32_t local = spec.workgroup_size[0];
    const bool shaped = spec.bindings.size() == 3 && spec.pc_fields.size() == 2
        && std::ranges::all_of(spec.bindings, [](const BindingSlot& b) {
               return b.format == Kakshya::GpuDataFormat::VEC2_U32;
           })
        && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
               return f.format == Kakshya::GpuDataFormat::UINT32;
           });
    const bool sized = local >= 1 && local <= 1024;
    if (!shaped || !sized) {
        return {};
    }

    Builder builder;
    return builder.stockham_pass(spec);
}

std::string emit_segmented_argmax(const ShaderSpec& spec)
{
    const uint32_t local = spec.workgroup_size[0];
    const bool shaped = spec.bindings.size() == 2 && spec.pc_fields.size() == 3
        && std::ranges::all_of(spec.bindings, [](const BindingSlot& b) {
               return b.format == Kakshya::GpuDataFormat::VEC2_U32;
           })
        && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
               return f.format == Kakshya::GpuDataFormat::UINT32;
           });
    const bool sized = local >= 2 && local <= 1024 && (local & (local - 1)) == 0;
    if (!shaped || !sized) {
        return {};
    }

    Builder builder;
    return builder.segmented_argmax(spec);
}

std::string emit_word_pair_map(const ShaderSpec& spec)
{
    const uint32_t local = spec.workgroup_size[0];
    const bool to_float = spec.word_op == WordPairOp::ToFloat32;
    const bool unary = word_pair_unary_op(spec.word_op);
    const size_t bindings = unary ? 2U : 3U;
    const auto expected = [&](size_t index) {
        return to_float && index + 1 == bindings ? Kakshya::GpuDataFormat::FLOAT32 : Kakshya::GpuDataFormat::VEC2_U32;
    };
    bool formats = spec.bindings.size() == bindings;
    for (size_t i = 0; formats && i < spec.bindings.size(); ++i) {
        formats = spec.bindings[i].format == expected(i);
    }
    const size_t constants = unary ? 1U : 3U;
    const bool shaped = formats && spec.pc_fields.size() == constants
        && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
               return f.format == Kakshya::GpuDataFormat::UINT32;
           });
    const bool sized = local >= 1 && local <= 1024;
    if (!shaped || !sized) {
        return {};
    }

    Builder builder;
    return builder.word_pair_map(spec);
}

} // namespace MayaFlux::Portal::Graphics::detail
