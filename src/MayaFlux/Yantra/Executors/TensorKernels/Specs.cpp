#include "Specs.hpp"

#include "Layouts.hpp"

#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"

namespace MayaFlux::Yantra::TensorKernels {

namespace {

    using Kakshya::GpuDataFormat;
    using Portal::Graphics::BindingDirection;
    using Portal::Graphics::KernelOp;
    using Portal::Graphics::KernelTemplate;
    using Portal::Graphics::ShaderID;
    using Portal::Graphics::ShaderSpec;

    [[nodiscard]] KernelOp op_of(Activation function)
    {
        switch (function) {
        case Activation::None:
            return KernelOp::ScaleOffset;
        case Activation::Relu:
            return KernelOp::Relu;
        case Activation::Sigmoid:
            return KernelOp::Sigmoid;
        case Activation::Gelu:
            return KernelOp::Gelu;
        case Activation::Log:
            return KernelOp::Log;
        case Activation::Exp:
            return KernelOp::Exp;
        case Activation::Tanh:
            return KernelOp::Tanh;
        case Activation::Silu:
            return KernelOp::Silu;
        case Activation::Hardswish:
            return KernelOp::Hardswish;
        case Activation::Elu:
            return KernelOp::Elu;
        case Activation::LeakyRelu:
            return KernelOp::LeakyRelu;
        case Activation::Softplus:
            return KernelOp::Softplus;
        case Activation::GeluTanh:
            return KernelOp::GeluTanh;
        case Activation::Abs:
            return KernelOp::Abs;
        case Activation::Sqrt:
            return KernelOp::Sqrt;
        case Activation::Power:
            return KernelOp::Pow;
        case Activation::Clamp:
            return KernelOp::Clip;
        case Activation::Sin:
            return KernelOp::Sin;
        case Activation::Cos:
            return KernelOp::Cos;
        case Activation::Erf:
            return KernelOp::Erf;
        case Activation::Floor:
            return KernelOp::Floor;
        case Activation::Ceil:
            return KernelOp::Ceil;
        case Activation::Round:
            return KernelOp::Round;
        case Activation::Truncate:
            return KernelOp::Trunc;
        case Activation::Sign:
            return KernelOp::Sign;
        case Activation::Tan:
            return KernelOp::Tan;
        case Activation::Asin:
            return KernelOp::Asin;
        case Activation::Acos:
            return KernelOp::Acos;
        case Activation::Atan:
            return KernelOp::Atan;
        case Activation::Sinh:
            return KernelOp::Sinh;
        case Activation::Cosh:
            return KernelOp::Cosh;
        case Activation::Expm1:
            return KernelOp::Expm1;
        case Activation::IsNan:
            return KernelOp::IsNan;
        case Activation::IsInfinite:
            return KernelOp::IsInf;
        }
        detail::refuse("Map has no such function");
    }

    [[nodiscard]] KernelOp op_of(Arithmetic op)
    {
        switch (op) {
        case Arithmetic::Add:
            return KernelOp::Add;
        case Arithmetic::Subtract:
            return KernelOp::Sub;
        case Arithmetic::Multiply:
            return KernelOp::Multiply;
        case Arithmetic::Divide:
            return KernelOp::Divide;
        case Arithmetic::Larger:
            return KernelOp::MaxTwo;
        case Arithmetic::Smaller:
            return KernelOp::Min;
        case Arithmetic::Equal:
            return KernelOp::Equal;
        case Arithmetic::Greater:
            return KernelOp::Greater;
        case Arithmetic::AtLeast:
            return KernelOp::CompareGE;
        case Arithmetic::Fill:
            return KernelOp::Fill;
        case Arithmetic::Angle:
            return KernelOp::Atan2;
        case Arithmetic::FloorDivide:
            return KernelOp::FloorDivide;
        case Arithmetic::Remainder:
            return KernelOp::Remainder;
        }
        detail::refuse("Combine has no such operation");
    }

    void fields(ShaderSpec::Assemble& assemble, std::initializer_list<const char*> names, GpuDataFormat format)
    {
        for (const char* name : names) {
            assemble.pc(name, format);
        }
    }

    void operands(ShaderSpec::Assemble& assemble, std::initializer_list<const char*> names)
    {
        for (const char* name : names) {
            assemble.ssbo(name, BindingDirection::Input, GpuDataFormat::FLOAT32);
        }
        assemble.ssbo("result", BindingDirection::Output, GpuDataFormat::FLOAT32);
    }

    /** The shader of each operation of one kind. An id is good for as long as the foundry holds the shader. */
    template <typename Operation>
    class Loaded {
    public:
        [[nodiscard]] GpuComputeConfig config(Operation op, size_t push_bytes, ShaderSpec (*spec)(Operation))
        {
            auto& foundry = Portal::Graphics::get_shader_foundry();
            auto& held = m_ids.at(static_cast<size_t>(op));
            ShaderID id = held.load(std::memory_order_acquire);
            if (!foundry.is_loaded(id)) {
                id = foundry.load_shader(spec(op));
                held.store(id, std::memory_order_release);
            }
            return { .shader_path = {}, .workgroup_size = { element_workgroup, 1, 1 }, .push_constant_size = push_bytes, .shader_id = id };
        }

    private:
        std::array<std::atomic<ShaderID>, Reflect::enum_count<Operation>()> m_ids {};
    };

}

SpecKernel::SpecKernel(ShaderSpec spec)
    : m_held(std::make_shared<Held>())
{
    if (!spec.addressed) {
        detail::refuse("SpecKernel: a kernel that a stage runs reaches its buffers by address; give the spec addressed()");
    }
    m_held->spec = std::move(spec);
}

GpuComputeConfig SpecKernel::config() const
{
    auto& foundry = Portal::Graphics::get_shader_foundry();
    ShaderID id = m_held->id.load(std::memory_order_acquire);
    if (!foundry.is_loaded(id)) {
        id = foundry.load_shader(m_held->spec);
        if (id == Portal::Graphics::INVALID_SHADER) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpecKernel: the kernel does not compile");
        }
        m_held->id.store(id, std::memory_order_release);
    }
    return { .shader_path = {}, .workgroup_size = m_held->spec.workgroup_size, .push_constant_size = m_held->spec.push_constant_bytes, .shader_id = id };
}

void SpecKernel::check(size_t addresses, std::span<const GpuDataFormat> fields) const
{
    const auto& spec = m_held->spec;
    if (addresses != spec.bindings.size()) {
        detail::refuse(std::format("SpecKernel: the kernel has {} buffers and was given {} addresses", spec.bindings.size(), addresses));
    }
    if (!std::ranges::equal(fields, spec.pc_fields, {}, {}, &Portal::Graphics::PushConstantField::format)) {
        detail::refuse(std::format("SpecKernel: the {} numbers given are not the {} push constants of the kernel, or of other types", fields.size(), spec.pc_fields.size()));
    }
    if (spec.workgroup_size[1] != 1 || spec.workgroup_size[2] != 1) {
        detail::refuse("SpecKernel: a stage counts its invocations along x, so the workgroup has one along y and z");
    }
}

ShaderSpec map_spec(Activation function)
{
    ShaderSpec::Assemble assemble;
    assemble.tmpl(KernelTemplate::StridedMap).addressed().op(op_of(function)).workgroup(element_workgroup);
    operands(assemble, { "source" });
    fields(assemble, { "rows", "inner", "source_stride", "result_stride" }, GpuDataFormat::UINT32);
    fields(assemble, { "scale", "shift", "first", "second" }, GpuDataFormat::FLOAT32);
    return assemble.build();
}

ShaderSpec combine_spec(Arithmetic op)
{
    ShaderSpec::Assemble assemble;
    assemble.tmpl(KernelTemplate::StridedPair).addressed().op(op_of(op)).workgroup(element_workgroup);
    operands(assemble, { "a", "b" });
    fields(assemble, { "extent_0", "extent_1", "extent_2", "extent_3" }, GpuDataFormat::UINT32);
    fields(assemble, { "a_stride_0", "a_stride_1", "a_stride_2", "a_stride_3" }, GpuDataFormat::UINT32);
    fields(assemble, { "b_stride_0", "b_stride_1", "b_stride_2", "b_stride_3", "count" }, GpuDataFormat::UINT32);
    return assemble.pc("value").build();
}

ShaderSpec elements_spec(Arithmetic op)
{
    ShaderSpec::Assemble assemble;
    assemble.tmpl(KernelTemplate::Elementwise).addressed().op(op_of(op)).workgroup(element_workgroup);
    operands(assemble, { "a", "b" });
    return assemble.pc("count", GpuDataFormat::UINT32).build();
}

GpuComputeConfig map_config(Activation function)
{
    static Loaded<Activation> loaded;
    return loaded.config(function, sizeof(StridedMapPC), &map_spec);
}

GpuComputeConfig combine_config(Arithmetic op)
{
    static Loaded<Arithmetic> loaded;
    return loaded.config(op, sizeof(StridedPairPC), &combine_spec);
}

GpuComputeConfig elements_config(Arithmetic op)
{
    static Loaded<Arithmetic> loaded;
    return loaded.config(op, sizeof(AddPC), &elements_spec);
}

} // namespace MayaFlux::Yantra::TensorKernels
