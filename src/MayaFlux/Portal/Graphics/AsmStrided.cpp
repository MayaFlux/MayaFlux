#include "ShaderSpec.hpp"

/**
 * @file AsmStrided.cpp
 * @brief SPIR-V assembly emitter of the kernels over addressed float32 tensors.
 *
 * KernelTemplate::StridedMap applies a function to runs of floats, StridedPair combines two
 * tensors of up to four axes, and an addressed Elementwise combines two sequences. One thread
 * makes one element. Threads are numbered along x and then y, so a dispatch too large for one
 * axis continues on the next, and those past the last element write nothing.
 */

namespace MayaFlux::Portal::Graphics::detail {

namespace {

    using Id = std::string;
    using Format = Kakshya::GpuDataFormat;

    class Strided {
    public:
        explicit Strided(const ShaderSpec& spec)
            : m_spec(spec)
        {
        }

        /** The decorations, then the globals and entry point. Both empty when the spec has no such op. */
        [[nodiscard]] std::pair<std::string, std::string> build()
        {
            const Id gid = ins("%v3u32", "OpLoad", { "%gid_var" });
            const Id groups = ins("%v3u32", "OpLoad", { "%nwg_var" });
            const Id row_of_threads = umul(umul(part(gid, 1), part(groups, 0)), u(m_spec.workgroup_size[0]));
            const Id index = uadd(part(gid, 0), row_of_threads);

            const bool made = m_spec.tmpl == KernelTemplate::StridedMap ? map(index)
                : m_spec.tmpl == KernelTemplate::StridedPair            ? pair(index)
                                                                        : elements(index);
            if (!made) {
                return {};
            }

            std::string out;
            out += "%nwg_var = OpVariable %ptr_in_v3u32 Input\n";
            out += "%st_floats = OpTypeRuntimeArray %f32\n";
            out += "%st_block = OpTypeStruct %st_floats\n";
            out += "%st_p_block = OpTypePointer PhysicalStorageBuffer %st_block\n";
            out += "%st_p_local = OpTypePointer Function %f32\n";
            for (const uint32_t value : m_words) {
                out += std::format("%st_u{} = OpConstant %u32 {}\n", value, value);
            }
            for (const uint32_t bits : m_floats) {
                out += std::format("%st_f{} = OpConstant %f32 {}\n", bits, std::bit_cast<float>(bits));
            }
            out += "%main = OpFunction %void None %voidfn\n";
            out += "%entry = OpLabel\n";
            out += "%st_held = OpVariable %st_p_local Function\n";
            out += m_text;
            out += "OpBranch %st_done\n";
            out += "%st_done = OpLabel\n";
            out += "OpReturn\n";
            out += "OpFunctionEnd\n";
            return { m_decorations, std::move(out) };
        }

    private:
        const ShaderSpec& m_spec;
        std::string m_text;
        std::set<uint32_t> m_words;
        std::set<uint32_t> m_floats;
        std::string m_decorations;
        uint32_t m_next { 0 };
        uint32_t m_labels { 0 };

        Id ins(std::string_view type, std::string_view opcode, std::initializer_list<std::string_view> args)
        {
            Id id = "%st" + std::to_string(m_next++);
            m_text += std::format("{} = {} {}", id, opcode, type);
            for (const auto& arg : args) {
                m_text += ' ';
                m_text += arg;
            }
            m_text += '\n';
            return id;
        }

        Id u(uint32_t value)
        {
            m_words.insert(value);
            return "%st_u" + std::to_string(value);
        }

        Id f(float value)
        {
            const auto bits = std::bit_cast<uint32_t>(value);
            m_floats.insert(bits);
            return "%st_f" + std::to_string(bits);
        }

        Id part(const Id& vector, uint32_t which) { return ins("%u32", "OpCompositeExtract", { vector, std::to_string(which) }); }
        Id uadd(const Id& a, const Id& b) { return ins("%u32", "OpIAdd", { a, b }); }
        Id umul(const Id& a, const Id& b) { return ins("%u32", "OpIMul", { a, b }); }
        Id udiv(const Id& a, const Id& b) { return ins("%u32", "OpUDiv", { a, b }); }
        Id umod(const Id& a, const Id& b) { return ins("%u32", "OpUMod", { a, b }); }

        Id fadd(const Id& a, const Id& b) { return ins("%f32", "OpFAdd", { a, b }); }
        Id fsub(const Id& a, const Id& b) { return ins("%f32", "OpFSub", { a, b }); }
        Id fmul(const Id& a, const Id& b) { return ins("%f32", "OpFMul", { a, b }); }
        Id fdiv(const Id& a, const Id& b) { return ins("%f32", "OpFDiv", { a, b }); }
        Id fneg(const Id& a) { return ins("%f32", "OpFNegate", { a }); }
        Id call(std::string_view name, const Id& a) { return ins("%f32", "OpExtInst", { "%glsl", name, a }); }
        Id call(std::string_view name, const Id& a, const Id& b) { return ins("%f32", "OpExtInst", { "%glsl", name, a, b }); }

        Id above(const Id& a, const Id& b) { return ins("%bool", "OpFOrdGreaterThan", { a, b }); }
        Id below(const Id& a, const Id& b) { return ins("%bool", "OpFOrdLessThan", { a, b }); }
        Id at_least(const Id& a, const Id& b) { return ins("%bool", "OpFOrdGreaterThanEqual", { a, b }); }
        Id equal(const Id& a, const Id& b) { return ins("%bool", "OpFOrdEqual", { a, b }); }
        Id both(const Id& a, const Id& b) { return ins("%bool", "OpLogicalAnd", { a, b }); }
        Id pick(const Id& condition, const Id& a, const Id& b) { return ins("%f32", "OpSelect", { condition, a, b }); }

        /** An operation the driver must not fuse with another. */
        Id exact(Id id)
        {
            m_decorations += "OpDecorate " + id + " NoContraction\n";
            return id;
        }

        /** A push constant by its position among the declared fields. */
        Id word(uint32_t field)
        {
            const Id member = u(static_cast<uint32_t>(m_spec.bindings.size()) + field);
            return ins("%u32", "OpLoad", { ins("%ppc_u32", "OpAccessChain", { "%pc", member }) });
        }

        Id number(uint32_t field)
        {
            const Id member = u(static_cast<uint32_t>(m_spec.bindings.size()) + field);
            return ins("%f32", "OpLoad", { ins("%ppc_f32", "OpAccessChain", { "%pc", member }) });
        }

        Id element(uint32_t binding, const Id& index)
        {
            const Id address = ins("%v2u32", "OpLoad", { ins("%ppc_v2u32", "OpAccessChain", { "%pc", u(binding) }) });
            return ins("%pa_f32", "OpAccessChain", { ins("%st_p_block", "OpBitcast", { address }), u(0), index });
        }

        Id load(uint32_t binding, const Id& index) { return ins("%f32", "OpLoad", { element(binding, index), "Aligned", "4" }); }

        void store(uint32_t binding, const Id& index, const Id& value)
        {
            const Id at = element(binding, index);
            m_text += "OpStore " + at + " " + value + " Aligned 4\n";
        }

        void only_below(const Id& index, const Id& count)
        {
            const Id inside = ins("%bool", "OpULessThan", { index, count });
            m_text += "OpSelectionMerge %st_done None\n";
            m_text += "OpBranchConditional " + inside + " %st_work %st_done\n";
            m_text += "%st_work = OpLabel\n";
        }

        /** then() where a condition holds and otherwise() elsewhere, of which only one runs. */
        template <typename Then, typename Otherwise>
        Id either(const Id& condition, Then then, Otherwise otherwise)
        {
            const std::string tag = std::to_string(m_labels++);
            m_text += "OpSelectionMerge %st_m" + tag + " None\n";
            m_text += "OpBranchConditional " + condition + " %st_t" + tag + " %st_e" + tag + "\n";
            m_text += "%st_t" + tag + " = OpLabel\n";
            const Id first = then();
            m_text += "OpStore %st_held " + first + "\nOpBranch %st_m" + tag + "\n";
            m_text += "%st_e" + tag + " = OpLabel\n";
            const Id second = otherwise();
            m_text += "OpStore %st_held " + second + "\nOpBranch %st_m" + tag + "\n";
            m_text += "%st_m" + tag + " = OpLabel\n";
            return ins("%f32", "OpLoad", { "%st_held" });
        }

        bool map(const Id& index)
        {
            const Id inner = word(1);
            only_below(index, umul(word(0), inner));
            const Id row = udiv(index, inner);
            const Id i = umod(index, inner);
            const Id read = load(0, uadd(umul(row, word(2)), i));
            const auto value = function(fadd(fmul(read, number(4)), number(5)));
            if (!value) {
                return false;
            }
            store(1, uadd(umul(row, word(3)), i), *value);
            return true;
        }

        bool pair(const Id& index)
        {
            constexpr uint32_t axes = 4;
            only_below(index, word(3 * axes));
            Id rest = index;
            Id at_a = u(0);
            Id at_b = u(0);
            for (uint32_t axis = axes; axis-- > 0;) {
                const Id extent = word(axis);
                const Id at = umod(rest, extent);
                at_a = uadd(at_a, umul(at, word(axes + axis)));
                at_b = uadd(at_b, umul(at, word(2 * axes + axis)));
                rest = udiv(rest, extent);
            }
            const Id a = load(0, at_a);
            const Id b = load(1, at_b);
            const auto value = m_spec.op == KernelOp::Fill
                ? std::optional(pick(ins("%bool", "OpFUnordNotEqual", { b, f(0.0F) }), number(3 * axes + 1), a))
                : combine(a, b);
            if (!value) {
                return false;
            }
            store(2, index, *value);
            return true;
        }

        bool elements(const Id& index)
        {
            only_below(index, word(0));
            const Id a = load(0, index);
            const auto value = combine(a, load(1, index));
            if (!value) {
                return false;
            }
            store(2, index, *value);
            return true;
        }

        std::optional<Id> combine(const Id& a, const Id& b)
        {
            switch (m_spec.op) {
            case KernelOp::Add:
                return fadd(a, b);
            case KernelOp::Sub:
                return fsub(a, b);
            case KernelOp::Multiply:
                return fmul(a, b);
            case KernelOp::Divide:
                return fdiv(a, b);
            case KernelOp::MaxTwo:
                return call("FMax", a, b);
            case KernelOp::Min:
                return call("FMin", a, b);
            case KernelOp::Equal:
                return pick(equal(a, b), f(1.0F), f(0.0F));
            case KernelOp::Greater:
                return pick(above(a, b), f(1.0F), f(0.0F));
            case KernelOp::CompareGE:
                return pick(at_least(a, b), f(1.0F), f(0.0F));
            case KernelOp::Atan2:
                return angle(a, b);
            case KernelOp::FloorDivide:
                return parted(a, b).first;
            case KernelOp::Remainder:
                return parted(a, b).second;
            default:
                return std::nullopt;
            }
        }

        std::optional<Id> function(const Id& x)
        {
            const Id zero = f(0.0F);
            const Id one = f(1.0F);
            switch (m_spec.op) {
            case KernelOp::ScaleOffset:
                return x;
            case KernelOp::Abs:
                return call("FAbs", x);
            case KernelOp::Sqrt:
                return call("Sqrt", x);
            case KernelOp::Exp:
                return call("Exp", x);
            case KernelOp::Log:
                return call("Log", x);
            case KernelOp::Tanh:
                return bounded_tanh(x);
            case KernelOp::Sin:
                return wave(x, 0.0F);
            case KernelOp::Cos:
                return wave(x, 1.0F);
            case KernelOp::Erf:
                return erf(x);
            case KernelOp::Floor:
                return call("Floor", x);
            case KernelOp::Ceil:
                return call("Ceil", x);
            case KernelOp::Round:
                return call("RoundEven", x);
            case KernelOp::Trunc:
                return call("Trunc", x);
            case KernelOp::Sign:
                return pick(above(x, zero), one, pick(below(x, zero), f(-1.0F), x));
            case KernelOp::Tan:
                return fdiv(wave(x, 0.0F), wave(x, 1.0F));
            case KernelOp::Asin:
                return within_one(x, angle(x, beside(x)));
            case KernelOp::Acos:
                return within_one(x, angle(beside(x), x));
            case KernelOp::Atan:
                return pick(is_nan(x), x, angle(x, one));
            case KernelOp::Sinh:
                return sinh(x);
            case KernelOp::Cosh: {
                const auto [half, rest] = halved_exponentials(x);
                return fadd(half, rest);
            }
            case KernelOp::Expm1:
                return pick(below(call("FAbs", x), f(0.5F)), fmul(x, polynomial(x, k_expm1)), fsub(call("Exp", x), one));
            case KernelOp::IsNan:
                return pick(is_nan(x), one, zero);
            case KernelOp::IsInf:
                return pick(ins("%bool", "OpIEqual", { size_bits(x), u(k_infinite) }), one, zero);
            case KernelOp::Clip:
                return call("FMin", call("FMax", x, number(6)), number(7));
            case KernelOp::Pow:
                return power(x, number(6));
            case KernelOp::Relu:
                return call("FMax", x, zero);
            case KernelOp::Sigmoid:
                return fdiv(one, fadd(one, call("Exp", fneg(x))));
            case KernelOp::Gelu:
                return gelu(x);
            case KernelOp::GeluTanh: {
                const Id cubed = fmul(fmul(fmul(f(0.044715F), x), x), x);
                const Id bent = bounded_tanh(fmul(f(0.7978845608028654F), fadd(x, cubed)));
                return fmul(fmul(f(0.5F), x), fadd(one, bent));
            }
            case KernelOp::Silu:
                return fdiv(x, fadd(one, call("Exp", fneg(x))));
            case KernelOp::Hardswish:
                return fdiv(fmul(x, held_between(fadd(x, f(3.0F)), zero, f(6.0F))), f(6.0F));
            case KernelOp::Elu: {
                const Id first = number(6);
                return pick(above(x, zero), x, fmul(first, fsub(call("Exp", x), one)));
            }
            case KernelOp::LeakyRelu:
                return pick(above(x, zero), x, fmul(number(6), x));
            case KernelOp::Softplus: {
                const Id first = number(6);
                const Id scaled = fmul(first, x);
                const Id tail = call("Log", fadd(one, call("Exp", fneg(call("FAbs", scaled)))));
                return fdiv(fadd(call("FMax", scaled, zero), tail), first);
            }
            default:
                return std::nullopt;
            }
        }

        Id held_between(const Id& x, const Id& least, const Id& most) { return ins("%f32", "OpExtInst", { "%glsl", "FClamp", x, least, most }); }

        /** 1/n! from the ninth down, which times x make exp(x) - 1 of a small x. */
        static constexpr std::array k_expm1 { 2.7557319e-6F, 2.4801587e-5F, 1.9841270e-4F, 1.3888889e-3F, 8.3333333e-3F, 4.1666667e-2F, 1.6666667e-1F, 0.5F, 1.0F };
        static constexpr uint32_t k_infinite = 0x7f800000U;

        /** The bits of a float without its sign, which order as the sizes do. What is not a number is above infinity. */
        Id size_bits(const Id& x) { return ins("%u32", "OpBitwiseAnd", { ins("%u32", "OpBitcast", { x }), u(0x7fffffffU) }); }
        Id is_nan(const Id& x) { return ins("%bool", "OpUGreaterThan", { size_bits(x), u(k_infinite) }); }

        /** The other leg of a right triangle with a long side of 1. */
        Id beside(const Id& x) { return call("Sqrt", call("FMax", fmul(fsub(f(1.0F), x), fadd(f(1.0F), x)), f(0.0F))); }

        /** A value where x is from -1 to 1, and not a number elsewhere. */
        Id within_one(const Id& x, const Id& value)
        {
            return pick(ins("%bool", "OpFOrdLessThanEqual", { call("FAbs", x), f(1.0F) }), value, ins("%f32", "OpBitcast", { u(0x7fc00000U) }));
        }

        /** exp(|x|) / 2 and exp(-|x|) / 2, by the root of the exponential so that the half overflows only where it has to. */
        std::pair<Id, Id> halved_exponentials(const Id& x)
        {
            const Id root = call("Exp", fmul(call("FAbs", x), f(0.5F)));
            const Id half = exact(fmul(exact(fmul(root, f(0.5F))), root));
            return { half, fdiv(f(0.25F), half) };
        }

        Id sinh(const Id& x)
        {
            constexpr std::array near { 2.7557319e-6F, 1.9841270e-4F, 8.3333333e-3F, 1.6666667e-1F, 1.0F };
            const auto [half, rest] = halved_exponentials(x);
            const Id size = fsub(half, rest);
            const Id far = pick(below(x, f(0.0F)), fneg(size), size);
            return pick(below(call("FAbs", x), f(1.0F)), fmul(x, polynomial(fmul(x, x), near)), far);
        }

        /** tanh, held where it is 1 in a float, since the built-in one may overflow far out. */
        Id bounded_tanh(const Id& x) { return call("Tanh", held_between(x, f(-10.0F), f(10.0F))); }

        /** A polynomial, its coefficients from the highest power down. */
        Id polynomial(const Id& x, std::span<const float> coefficients)
        {
            Id sum = f(coefficients.front());
            for (const float next : coefficients.subspan(1)) {
                sum = fadd(fmul(sum, x), f(next));
            }
            return sum;
        }

        /**
         * sin, or cos a quarter turn on. The built-in ones need not be closer than 2^-11, nor hold past pi. What is left
         * of x without its quarter turns is exact to 10000. Far out, where floats lie turns apart, it is a number from -1 to 1.
         */
        Id wave(const Id& x, float quarters_on)
        {
            constexpr std::array sine { -1.9515295891e-4F, 8.3321608736e-3F, -1.6666654611e-1F };
            constexpr std::array cosine { 2.443315711809948e-5F, -1.388731625493765e-3F, 4.166664568298827e-2F };
            const Id zero = f(0.0F);
            const Id turns = call("RoundEven", exact(fmul(x, f(0.63661977236758134F))));
            Id rest = x;
            for (const float part_of_turn : { 1.5703125F, 4.837512969970703125e-4F, 7.54978995489188216e-8F }) {
                rest = exact(fsub(rest, exact(fmul(turns, f(part_of_turn)))));
            }
            rest = pick(above(call("FAbs", rest), f(1.0F)), zero, rest);
            const Id z = fmul(rest, rest);
            const Id along = fadd(rest, fmul(fmul(rest, z), polynomial(z, sine)));
            const Id up = fadd(fsub(f(1.0F), fmul(f(0.5F), z)), fmul(fmul(z, z), polynomial(z, cosine)));

            const Id from = fadd(turns, f(quarters_on));
            const Id quarter = fsub(from, fmul(f(4.0F), call("Floor", fmul(from, f(0.25F)))));
            const Id odd = fsub(quarter, fmul(f(2.0F), call("Floor", fmul(quarter, f(0.5F)))));
            const Id size = pick(equal(odd, f(1.0F)), up, along);
            return pick(at_least(quarter, f(2.0F)), fneg(size), size);
        }

        Id erf(const Id& x)
        {
            constexpr std::array inside { 7.853861353153693e-5F, -8.010193625184903e-4F, 5.188327685732524e-3F, -2.685381193529856e-2F,
                1.128358514861418e-1F, -3.761262582423300e-1F, 1.128379165726710F };
            constexpr std::array outside { 2.326819970068386e-2F, -1.387039388740657e-1F, 3.687424674597105e-1F, -5.824733027278666e-1F,
                6.210004621745983e-1F, -4.944515323274145e-1F, 3.404879937665872e-1F, -2.741127028184656e-1F, 5.638259427386472e-1F };
            const Id one = f(1.0F);
            const Id size = call("FAbs", x);
            const Id far = held_between(size, one, f(4.0F));
            const Id over = fdiv(one, far);
            const Id tail = fmul(fmul(call("Exp", fmul(fneg(far), far)), over), polynomial(fmul(over, over), outside));
            const Id beyond = fsub(one, tail);
            return pick(at_least(size, one), pick(below(x, f(0.0F)), fneg(beyond), beyond), fmul(x, polynomial(fmul(x, x), inside)));
        }

        Id gelu(const Id& x)
        {
            const Id one = f(1.0F);
            const Id z = fmul(call("FAbs", x), f(0.70710678118654752F));
            const Id t = fdiv(one, fadd(one, fmul(f(0.3275911F), z)));
            Id sum = fadd(f(-1.453152027F), fmul(t, f(1.061405429F)));
            sum = fadd(f(1.421413741F), fmul(t, sum));
            sum = fadd(f(-0.284496736F), fmul(t, sum));
            sum = fadd(f(0.254829592F), fmul(t, sum));
            const Id poly = fmul(t, sum);
            const Id tail = fmul(fmul(f(0.5F), poly), call("Exp", fmul(fneg(z), z)));
            return fmul(x, pick(at_least(x, f(0.0F)), fsub(one, tail), tail));
        }

        /** x to any power: small whole ones by multiplying, and those of a negative x only when they are whole. */
        Id power(const Id& x, const Id& p)
        {
            constexpr uint32_t most = 8;
            const Id zero = f(0.0F);
            const Id one = f(1.0F);
            const Id whole = equal(p, call("Floor", p));
            const Id size = call("FAbs", p);
            const Id few = both(whole, ins("%bool", "OpFOrdLessThanEqual", { size, f(static_cast<float>(most)) }));
            return either(
                few,
                [&] {
                    Id product = one;
                    for (uint32_t i = 0; i < most; ++i) {
                        product = pick(below(f(static_cast<float>(i)), size), fmul(product, x), product);
                    }
                    return pick(below(p, zero), fdiv(one, product), product);
                },
                [&] {
                    const Id distance = call("FAbs", x);
                    const Id raised = call("Pow", distance, p);
                    const Id even = equal(ins("%f32", "OpFMod", { p, f(2.0F) }), zero);
                    const Id none = ins("%f32", "OpBitcast", { u(0x7fc00000U) });
                    const Id negative = pick(whole, pick(even, raised, fneg(raised)), none);
                    const Id at_zero = pick(above(p, zero), zero, fdiv(one, distance));
                    return pick(equal(x, zero), at_zero, pick(above(x, zero), raised, negative));
                });
        }

        /** The angle of the point x along and y up. The built-in one may be thousands of units in the last place off. */
        Id angle(const Id& y, const Id& x)
        {
            const Id zero = f(0.0F);
            const Id one = f(1.0F);
            const Id along = call("FAbs", x);
            const Id up = call("FAbs", y);
            const Id larger = call("FMax", along, up);
            const Id ratio = fdiv(call("FMin", along, up), larger);
            const Id steep = above(ratio, f(0.4142135623730950F));
            const Id t = pick(steep, fdiv(fsub(ratio, one), fadd(ratio, one)), ratio);
            Id turn = pick(steep, f(0.7853981633974483F), zero);
            const Id z = fmul(t, t);
            Id sum = fsub(fmul(f(8.05374449538e-2F), z), f(1.38776856032e-1F));
            sum = fadd(fmul(sum, z), f(1.99777106478e-1F));
            sum = fsub(fmul(sum, z), f(3.33329491539e-1F));
            turn = fadd(turn, fadd(fmul(fmul(sum, z), t), t));
            turn = pick(above(up, along), fsub(f(1.5707963267948966F), turn), turn);
            turn = pick(below(x, zero), fsub(f(3.1415926535897932F), turn), turn);
            turn = pick(below(y, zero), fneg(turn), turn);
            return pick(equal(larger, zero), zero, turn);
        }

        /** How often y goes into x, rounded down, and what is left: whole for whole numbers, however the quotient is rounded. */
        std::pair<Id, Id> parted(const Id& x, const Id& y)
        {
            const Id zero = f(0.0F);
            const Id one = f(1.0F);
            const Id times = call("Floor", exact(fdiv(x, y)));
            const Id rest = exact(fsub(x, exact(fmul(times, y))));
            const Id side = pick(below(y, zero), f(-1.0F), one);
            const Id sided = fmul(rest, side);
            const Id over = below(sided, zero);
            const Id under = at_least(sided, fmul(y, side));
            return {
                pick(over, exact(fsub(times, one)), pick(under, exact(fadd(times, one)), times)),
                pick(over, exact(fadd(rest, y)), pick(under, exact(fsub(rest, y)), rest)),
            };
        }
    };

    [[nodiscard]] bool has_fields(const ShaderSpec& spec, size_t bindings, size_t words, size_t numbers)
    {
        return spec.bindings.size() == bindings && spec.pc_fields.size() == words + numbers
            && std::ranges::all_of(spec.bindings, [](const BindingSlot& slot) { return slot.format == Format::FLOAT32; })
            && std::ranges::all_of(spec.pc_fields | std::views::take(words), [](const PushConstantField& field) { return field.format == Format::UINT32; })
            && std::ranges::all_of(spec.pc_fields | std::views::drop(words), [](const PushConstantField& field) { return field.format == Format::FLOAT32; });
    }

}

bool is_strided(const ShaderSpec& spec) noexcept
{
    return spec.tmpl == KernelTemplate::StridedMap || spec.tmpl == KernelTemplate::StridedPair
        || (spec.tmpl == KernelTemplate::Elementwise && spec.addressed);
}

bool is_strided_op(KernelOp op) noexcept
{
    return op >= KernelOp::Divide;
}

std::pair<std::string, std::string> emit_strided(const ShaderSpec& spec)
{
    const bool shaped = spec.tmpl == KernelTemplate::StridedMap ? has_fields(spec, 2, 4, 4)
        : spec.tmpl == KernelTemplate::StridedPair              ? has_fields(spec, 3, 13, 1)
                                                                : has_fields(spec, 3, 1, 0);
    const auto& local = spec.workgroup_size;
    if (!spec.addressed || !shaped || local[0] < 1 || local[0] > 1024 || local[1] != 1 || local[2] != 1) {
        return {};
    }
    return Strided(spec).build();
}

} // namespace MayaFlux::Portal::Graphics::detail
