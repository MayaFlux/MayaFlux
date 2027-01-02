#include "ShaderFoundry.hpp"

/**
 * @file AsmGenerator.cpp
 * @brief SPIR-V assembly and GLSL kernel emitters for ShaderSpec.
 *
 * The assembly path (emit_spirv_asm) covers all binding modalities and
 * kernel templates:
 *
 * SSBO (SCALAR_F32, VEC2_F32, VEC3_F32, VEC4_F32) — all KernelOps via
 * emit_elementwise_body. ArrayStride, element type, and pointer type derived
 * from GpuDataFormat. Scalar PC operands splatted to vector width via
 * OpCompositeConstruct before arithmetic.
 *
 * IMAGE_2D storage images — emit_image_body handles any number of Input/InOut
 * images and one Output image with all single- and two-operand KernelOps
 * applied per channel.
 *
 * TEXTURE_2D sampled images — emit_image_body loads each binding via
 * OpTypeSampledImage / OpImageSampleExplicitLod at normalised UV derived
 * from GlobalInvocationID divided by width/height PC fields (first two PC
 * fields by convention when TEXTURE_2D bindings are present).
 *
 * KernelTemplate::Reduction — emit_reduction_body emits a structured
 * workgroup tree reduction with OpLoopMerge, OpPhi for the stride variable,
 * OpULessThan active-thread guard, and two OpControlBarrier synchronisation
 * points per iteration. Supports KernelOp::Sum and KernelOp::Max.
 *
 * KernelTemplate::SegmentedReduction — emit_segmented_reduction reduces one
 * segment of word-pair doubles per workgroup. Sum, Max and Min combine in
 * IEEE double arithmetic emulated with 32-bit integer ops (AsmSoftDouble), so
 * no device float64 or int64 feature is used.
 *
 * KernelTemplate::FFT — emit_fft (AsmSoftDouble.cpp) runs a radix 2 FFT of
 * word-pair doubles with one workgroup per window, using the same soft-double
 * functions. Twiddle factors come from a binding filled by the host.
 *
 * KernelTemplate::LaggedPair — emit_lagged_pair (AsmSoftDouble.cpp) sums a
 * pairwise map of x[i] and x[i + lag] over a window for every lag in a range,
 * one workgroup per lag and window, optionally after removing the window mean.
 *
 * KernelTemplate::WordPairMap: emit_word_pair_map (AsmSoftDouble.cpp) applies
 * one soft-double operation (add, mul, div or sqrt) to word-pair doubles, one
 * thread per element.
 *
 * KernelTemplate::OverlapAdd: emit_overlap_add (AsmSoftDouble.cpp) adds the tapered
 * real parts of overlapping complex frames and divides by the summed squared taper,
 * one thread per output sample.
 *
 * KernelTemplate::ComplexMultiplyAccumulate: emit_complex_multiply_accumulate (AsmSoftDouble.cpp)
 * sums products of complex word-pair doubles over a number of terms, one thread per output element.
 *
 * KernelTemplate::StockhamPass: emit_stockham_pass (AsmSoftDouble.cpp) runs one pass of an
 * FFT of any power of two points, one invocation per butterfly.
 *
 * KernelTemplate::SegmentedArgMax: emit_segmented_argmax (AsmSoftDouble.cpp) finds
 * the first maximum of each segment of word-pair doubles and its index, one
 * workgroup per segment, comparing by the library order key with NaN smallest.
 *
 * KernelTemplate::Skin: emit_skin (AsmSkin.cpp) blends a palette of joint matrices for each
 * vertex of a MeshVertex buffer, one thread per vertex, and writes position, normal and tangent.
 *
 * KernelTemplate::StridedMap, StridedPair and an addressed Elementwise: emit_strided
 * (AsmStrided.cpp) applies a function to runs of floats, or combines two tensors of floats,
 * through device addresses, one thread per element.
 *
 * GLSL kernel path (emit_glsl_kernel) handles all three binding modalities
 * when spec.kernel is set via MF_KERNEL.
 */

namespace MayaFlux::Portal::Graphics::detail {

namespace {

    /**
     * Maps GpuDataFormat to the GLSL type name used in SSBO array declarations.
     */
    std::string_view glsl_type(Kakshya::GpuDataFormat fmt) noexcept
    {
        switch (fmt) {
        case Kakshya::GpuDataFormat::FLOAT32:
            return "float";
        case Kakshya::GpuDataFormat::VEC2_F32:
            return "vec2";
        case Kakshya::GpuDataFormat::VEC3_F32:
            return "vec3";
        case Kakshya::GpuDataFormat::VEC4_F32:
            return "vec4";
        case Kakshya::GpuDataFormat::MAT4_F32:
            return "mat4";
        case Kakshya::GpuDataFormat::VEC2_U32:
            return "uvec2";
        case Kakshya::GpuDataFormat::FLOAT64:
            return "double";
        case Kakshya::GpuDataFormat::VEC2_F64:
            return "dvec2";
        case Kakshya::GpuDataFormat::VEC3_F64:
            return "dvec3";
        case Kakshya::GpuDataFormat::VEC4_F64:
            return "dvec4";
        case Kakshya::GpuDataFormat::INT32:
            return "int";
        case Kakshya::GpuDataFormat::UINT32:
        case Kakshya::GpuDataFormat::UINT8:
        case Kakshya::GpuDataFormat::UINT16:
            return "uint";
        default:
            return "float";
        }
    }

    /**
     * Returns the SPIR-V type ID string for the element type of an SSBO binding.
     */
    std::string_view ssbo_elem_spirv_type(Kakshya::GpuDataFormat fmt) noexcept
    {
        switch (fmt) {
        case Kakshya::GpuDataFormat::VEC2_F32:
            return "%v2f32";
        case Kakshya::GpuDataFormat::VEC3_F32:
            return "%v3f32";
        case Kakshya::GpuDataFormat::VEC4_F32:
            return "%v4f32";
        case Kakshya::GpuDataFormat::VEC2_U32:
            return "%v2u32";
        case Kakshya::GpuDataFormat::UINT32:
        case Kakshya::GpuDataFormat::UINT8:
        case Kakshya::GpuDataFormat::UINT16:
            return "%u32";
        case Kakshya::GpuDataFormat::INT32:
            return "%i32";
        default:
            return "%f32";
        }
    }

    /**
     * Returns the component count for a GpuDataFormat SSBO element.
     * Scalar formats return 1.
     */
    uint32_t ssbo_elem_components(Kakshya::GpuDataFormat fmt) noexcept
    {
        switch (fmt) {
        case Kakshya::GpuDataFormat::VEC2_F32:
        case Kakshya::GpuDataFormat::VEC2_U32:
            return 2;
        case Kakshya::GpuDataFormat::VEC3_F32:
            return 3;
        case Kakshya::GpuDataFormat::VEC4_F32:
            return 4;
        default:
            return 1;
        }
    }

    /**
     * Emit a fixed header common to all generated compute kernels.
     * Assigns IDs for void, voidfn, u32, f32, v3u32, glsl extension import,
     * and the GlobalInvocationId builtin.
     */
    std::string emit_header(const ShaderSpec& spec)
    {
        const auto& ws = spec.workgroup_size;

        bool has_storage_image = false;
        bool has_input_image = false;
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::IMAGE_2D) {
                has_storage_image = true;
                if (b.direction != BindingDirection::Output)
                    has_input_image = true;
            }
        }

        std::string iface = "%gid_var";
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::IMAGE_2D)
                continue;
            if (b.modality == Kakshya::DataModality::TEXTURE_2D) {
                iface += " %tex_" + b.name;
                continue;
            }
            if (!spec.addressed)
                iface += " %buf_" + b.name;
        }
        if (has_storage_image) {
            for (const auto& b : spec.bindings) {
                if (b.modality == Kakshya::DataModality::IMAGE_2D)
                    iface += " %img_" + b.name;
            }
        }
        if (!spec.pc_fields.empty())
            iface += " %pc";

        if (spec.tmpl == KernelTemplate::Reduction) {
            iface += " %lid_var %shared_a";
            if (spec.op == KernelOp::MaxIndex) {
                iface += " %shared_idx";
            }
        } else if (spec.tmpl == KernelTemplate::Scan) {
            iface += " %lid_var %shared_a %shared_b";
        } else if (spec.tmpl == KernelTemplate::SegmentedReduction) {
            iface += " %lid_var %wgid_var %sr_shared";
        } else if (spec.tmpl == KernelTemplate::FFT) {
            iface += " %lid_var %wgid_var %fft_re %fft_im";
        } else if (spec.tmpl == KernelTemplate::LaggedPair) {
            iface += " %lid_var %wgid_var %lp_shared";
        } else if (spec.tmpl == KernelTemplate::WordPairMap || spec.tmpl == KernelTemplate::OverlapAdd
            || spec.tmpl == KernelTemplate::ComplexMultiplyAccumulate || spec.tmpl == KernelTemplate::StockhamPass) {
            iface += " %lid_var %wgid_var";
        } else if (spec.tmpl == KernelTemplate::SegmentedArgMax) {
            iface += " %lid_var %wgid_var %am_shared_v %am_shared_i";
        } else if (is_strided(spec)) {
            iface += " %nwg_var";
        }

        std::string o;
        o += "OpCapability Shader\n";
        if (spec.addressed)
            o += "OpCapability PhysicalStorageBufferAddresses\n";

        if (has_storage_image)
            o += "OpCapability StorageImageWriteWithoutFormat\n";
        if (has_input_image)
            o += "OpCapability StorageImageReadWithoutFormat\n";

        o += "%glsl = OpExtInstImport \"GLSL.std.450\"\n";
        o += spec.addressed ? "OpMemoryModel PhysicalStorageBuffer64 GLSL450\n" : "OpMemoryModel Logical GLSL450\n";
        o += "OpEntryPoint GLCompute %main \"main\" " + iface + "\n";
        o += "OpExecutionMode %main LocalSize "
            + std::to_string(ws[0]) + " "
            + std::to_string(ws[1]) + " "
            + std::to_string(ws[2]) + "\n\n";
        return o;
    }

    /**
     * Emit decorations for all SSBO bindings and push constant member offsets.
     */
    std::string emit_decorations(const ShaderSpec& spec)
    {
        std::string o;
        o += "OpDecorate %gid_var BuiltIn GlobalInvocationId\n";

        for (const auto& b : spec.bindings) {
            if (spec.addressed
                || b.modality == Kakshya::DataModality::TEXTURE_2D
                || b.modality == Kakshya::DataModality::IMAGE_2D)
                continue;

            const auto stride = static_cast<uint32_t>(Kakshya::gpu_data_format_bytes(b.format));
            o += "OpDecorate %rta_" + b.name + " ArrayStride "
                + std::to_string(stride) + "\n";
            o += "OpMemberDecorate %blk_" + b.name + " 0 Offset 0\n";
            o += "OpDecorate %blk_" + b.name + " Block\n";
            o += "OpDecorate %buf_" + b.name + " DescriptorSet " + std::to_string(b.set) + "\n";
            o += "OpDecorate %buf_" + b.name + " Binding "
                + std::to_string(b.binding_index) + "\n";
        }

        for (const auto& b : spec.bindings) {
            if (b.modality != Kakshya::DataModality::IMAGE_2D)
                continue;

            const std::string var = "%img_" + b.name;
            o += "OpDecorate " + var + " DescriptorSet " + std::to_string(b.set) + "\n";
            o += "OpDecorate " + var + " Binding "
                + std::to_string(b.binding_index) + "\n";

            if (b.direction == BindingDirection::Input) {
                o += "OpDecorate " + var + " NonWritable\n";
            } else if (b.direction == BindingDirection::Output) {
                o += "OpDecorate " + var + " NonReadable\n";
            }
        }

        for (const auto& b : spec.bindings) {
            if (b.modality != Kakshya::DataModality::TEXTURE_2D)
                continue;
            o += "OpDecorate %tex_" + b.name + " DescriptorSet " + std::to_string(b.set) + "\n";
            o += "OpDecorate %tex_" + b.name + " Binding "
                + std::to_string(b.binding_index) + "\n";
        }

        if (spec.tmpl == KernelTemplate::Reduction || spec.tmpl == KernelTemplate::Scan) {
            o += "OpDecorate %lid_var BuiltIn LocalInvocationId\n";
        } else if (spec.tmpl == KernelTemplate::SegmentedReduction || spec.tmpl == KernelTemplate::FFT
            || spec.tmpl == KernelTemplate::LaggedPair || spec.tmpl == KernelTemplate::WordPairMap
            || spec.tmpl == KernelTemplate::SegmentedArgMax || spec.tmpl == KernelTemplate::OverlapAdd
            || spec.tmpl == KernelTemplate::ComplexMultiplyAccumulate || spec.tmpl == KernelTemplate::StockhamPass) {
            o += "OpDecorate %lid_var BuiltIn LocalInvocationId\n";
            o += "OpDecorate %wgid_var BuiltIn WorkgroupId\n";
        } else if (is_strided(spec)) {
            o += "OpDecorate %nwg_var BuiltIn NumWorkgroups\n";
            o += "OpDecorate %st_floats ArrayStride 4\n";
            o += "OpDecorate %st_block Block\n";
            o += "OpMemberDecorate %st_block 0 Offset 0\n";
        }

        if (!spec.pc_fields.empty()) {
            o += "OpDecorate %pc_blk Block\n";
            const auto block = push_block_fields(spec.bindings, spec.pc_fields, spec.addressed);
            const auto layout = push_constant_layout(block);
            for (size_t i = 0; i < block.size(); ++i) {
                o += "OpMemberDecorate %pc_blk " + std::to_string(i)
                    + " Offset " + std::to_string(layout.offsets[i]) + "\n";
            }
        }
        o += "\n";
        return o;
    }

    /**
     * Emit type declarations for all used types, including void, voidfn, u32, f32,
     * v3u32, and the GlobalInvocationId builtin.
     */
    std::string emit_types(const ShaderSpec& spec)
    {
        std::string o;
        o += "%void   = OpTypeVoid\n";
        o += "%voidfn = OpTypeFunction %void\n";
        o += "%u32    = OpTypeInt 32 0\n";
        o += "%f32    = OpTypeFloat 32\n";
        o += "%v3u32  = OpTypeVector %u32 3\n";
        o += "%ptr_in_v3u32 = OpTypePointer Input %v3u32\n";
        o += "%gid_var = OpVariable %ptr_in_v3u32 Input\n\n";
        o += "%bool         = OpTypeBool\n";

        bool need_v2f32 = false;
        bool need_v3f32 = false;
        bool need_v4f32 = false;
        bool need_v2u32 = spec.addressed;

        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::TEXTURE_2D
                || b.modality == Kakshya::DataModality::IMAGE_2D)
                continue;
            switch (b.format) {
            case Kakshya::GpuDataFormat::VEC2_F32:
                need_v2f32 = true;
                break;
            case Kakshya::GpuDataFormat::VEC3_F32:
                need_v3f32 = true;
                break;
            case Kakshya::GpuDataFormat::VEC4_F32:
                need_v4f32 = true;
                break;
            case Kakshya::GpuDataFormat::VEC2_U32:
                need_v2u32 = true;
                break;
            default:
                break;
            }
        }

        if (need_v2f32)
            o += "%v2f32 = OpTypeVector %f32 2\n";
        if (need_v3f32)
            o += "%v3f32 = OpTypeVector %f32 3\n";
        if (need_v2u32)
            o += "%v2u32 = OpTypeVector %u32 2\n";

        bool need_i32 = false;
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::TEXTURE_2D
                || b.modality == Kakshya::DataModality::IMAGE_2D)
                continue;
            if (b.format == Kakshya::GpuDataFormat::INT32)
                need_i32 = true;
        }

        bool has_image_2d = false;
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::IMAGE_2D) {
                has_image_2d = true;
                break;
            }
        }
        if (need_v4f32 && !has_image_2d)
            o += "%v4f32 = OpTypeVector %f32 4\n";
        if (need_v2f32 || need_v3f32 || (need_v4f32 && !has_image_2d))
            o += "\n";
        if (need_i32 && !has_image_2d)
            o += "%i32 = OpTypeInt 32 1\n";

        for (const auto& b : spec.bindings) {
            if (spec.addressed
                || b.modality == Kakshya::DataModality::TEXTURE_2D
                || b.modality == Kakshya::DataModality::IMAGE_2D)
                continue;

            const std::string_view etype = ssbo_elem_spirv_type(b.format);
            o += "%rta_" + b.name + " = OpTypeRuntimeArray " + std::string(etype) + "\n";
            o += "%blk_" + b.name + " = OpTypeStruct %rta_" + b.name + "\n";
            o += "%pblk_" + b.name + " = OpTypePointer StorageBuffer %blk_" + b.name + "\n";
            o += "%buf_" + b.name + " = OpVariable %pblk_" + b.name + " StorageBuffer\n";
            o += "%pelem_" + b.name + " = OpTypePointer StorageBuffer "
                + std::string(etype) + "\n";
        }
        o += "\n";

        if (has_image_2d) {
            o += "%i32          = OpTypeInt 32 1\n";
            o += "%v2i32        = OpTypeVector %i32 2\n";
            o += "%v4f32        = OpTypeVector %f32 4\n";
            o += "%img_czero = OpConstant %f32 0.0\n";
            o += "%img_cone  = OpConstant %f32 1.0\n";
            o += "%ci0       = OpConstant %i32 0\n";
            o += "%ci1       = OpConstant %i32 1\n";
            o += "%img2d_t      = OpTypeImage %f32 2D 0 0 0 2 Unknown\n";
            o += "%ptr_img2d    = OpTypePointer UniformConstant %img2d_t\n";
            for (const auto& b : spec.bindings) {
                if (b.modality != Kakshya::DataModality::IMAGE_2D)
                    continue;
                o += "%img_" + b.name + " = OpVariable %ptr_img2d UniformConstant\n";
            }
            o += "\n";
        }

        bool has_texture_2d = false;
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::TEXTURE_2D) {
                has_texture_2d = true;
                break;
            }
        }

        if (has_texture_2d) {
            if (!need_v2f32 && !has_image_2d)
                o += "%v2f32      = OpTypeVector %f32 2\n";
            o += "%sampler_t  = OpTypeSampler\n";
            o += "%img2d_s_t  = OpTypeImage %f32 2D 0 0 0 1 Unknown\n";
            o += "%simgc_t    = OpTypeSampledImage %img2d_s_t\n";
            o += "%ptr_simg   = OpTypePointer UniformConstant %simgc_t\n";
            for (const auto& b : spec.bindings) {
                if (b.modality != Kakshya::DataModality::TEXTURE_2D)
                    continue;
                o += "%tex_" + b.name + " = OpVariable %ptr_simg UniformConstant\n";
            }
            o += "%lod_zero   = OpConstant %f32 0.0\n";
            o += "\n";
        }

        if (spec.tmpl == KernelTemplate::Reduction) {
            const uint32_t local = spec.workgroup_size[0];
            const std::string ls = std::to_string(local);
            const bool is_max_index = (spec.op == KernelOp::MaxIndex);

            o += "%lid_var  = OpVariable %ptr_in_v3u32 Input\n";
            o += "%arr_sh_t    = OpTypeArray %f32 %c" + ls + "u\n";
            o += "%psh_arr     = OpTypePointer Workgroup %arr_sh_t\n";
            o += "%shared_a    = OpVariable %psh_arr Workgroup\n";
            o += "%psh_f32     = OpTypePointer Workgroup %f32\n";

            if (is_max_index) {
                o += "%arr_shu_t   = OpTypeArray %u32 %c" + ls + "u\n";
                o += "%pshu_arr    = OpTypePointer Workgroup %arr_shu_t\n";
                o += "%shared_idx  = OpVariable %pshu_arr Workgroup\n";
                o += "%psh_u32     = OpTypePointer Workgroup %u32\n";
            }

            o += "%c" + ls + "u   = OpConstant %u32 " + ls + "\n";
            o += "%c2u         = OpConstant %u32 2\n";
            o += "%c264u       = OpConstant %u32 264\n";
            o += "\n";
        } else if (spec.tmpl == KernelTemplate::Scan) {
            const uint32_t local = spec.workgroup_size[0];
            const std::string ls = std::to_string(local);

            o += "%lid_var     = OpVariable %ptr_in_v3u32 Input\n";
            o += "%arr_sh_t    = OpTypeArray %f32 %c" + ls + "u\n";
            o += "%psh_arr     = OpTypePointer Workgroup %arr_sh_t\n";
            o += "%shared_a    = OpVariable %psh_arr Workgroup\n";
            o += "%shared_b    = OpVariable %psh_arr Workgroup\n";
            o += "%psh_f32     = OpTypePointer Workgroup %f32\n";
            o += "%c" + ls + "u   = OpConstant %u32 " + ls + "\n";
            o += "%c2u         = OpConstant %u32 2\n";
            o += "%c264u       = OpConstant %u32 264\n";
            o += "\n";
        }

        if (!spec.pc_fields.empty()) {
            bool pc_has_uint = false;
            bool pc_has_int = false;
            o += "%pc_blk = OpTypeStruct";
            for (const auto& f : push_block_fields(spec.bindings, spec.pc_fields, spec.addressed)) {
                o += " " + std::string(ssbo_elem_spirv_type(f.format));
                if (f.format == Kakshya::GpuDataFormat::UINT32) {
                    pc_has_uint = true;
                } else if (f.format == Kakshya::GpuDataFormat::INT32) {
                    pc_has_int = true;
                }
            }
            o += "\n";
            o += "%ppc     = OpTypePointer PushConstant %pc_blk\n";
            o += "%pc      = OpVariable %ppc PushConstant\n";
            o += "%ppc_f32 = OpTypePointer PushConstant %f32\n";
            if (pc_has_uint)
                o += "%ppc_u32 = OpTypePointer PushConstant %u32\n";
            if (pc_has_int)
                o += "%ppc_i32 = OpTypePointer PushConstant %i32\n";
            if (spec.addressed) {
                o += "%ppc_v2u32 = OpTypePointer PushConstant %v2u32\n";
                o += "%pa_v2u32 = OpTypePointer PhysicalStorageBuffer %v2u32\n";
                o += "%pa_f32 = OpTypePointer PhysicalStorageBuffer %f32\n";
            }
            o += "\n";
        }

        o += "%c0u = OpConstant %u32 0\n";
        o += "%c1u = OpConstant %u32 1\n";

        for (size_t i = 2; i < spec.pc_fields.size(); ++i) {
            o += "%c" + std::to_string(i) + "u = OpConstant %u32 "
                + std::to_string(i) + "\n";
        }

        o += "\n";
        return o;
    }

    /**
     * Emit the entry point body for the Elementwise template (also used
     * as the fallback for GeometryEmit).
     * Loads the index, loads PC fields, loads SSBO elements, applies op, stores.
     *
     * Fixed shape for a 3x3 Moore-neighborhood sum over a single input SSBO
     * (scalar element format: FLOAT32, UINT32, or INT32), written to a single
     * output SSBO of the same element count. Grid width and height are read
     * from the first two PC fields, mirroring emit_image_body's width/height
     * PC convention. Invocations outside width by height write nothing, and
     * neighbor reads past an edge clamp to the nearest in-bounds cell.
     *
     * The op field selects how the center cell's own value and the eight-
     * neighbor sum combine into the output: Add sums center plus neighbor
     * sum, Sub subtracts neighbor sum from center, Multiply scales center by
     * neighbor sum. Any other op copies the neighbor sum through unchanged,
     * matching emit_elementwise_body's own default-case convention.
     */
    std::string emit_stencil_body(const ShaderSpec& spec)
    {
        const BindingSlot* in_ssbo = nullptr;
        const BindingSlot* out_ssbo = nullptr;
        for (const auto& b : spec.bindings) {
            if (b.direction == BindingDirection::Output && !out_ssbo) {
                out_ssbo = &b;
            } else if (b.direction != BindingDirection::Output && !in_ssbo) {
                in_ssbo = &b;
            }
        }

        const std::string_view etype = ssbo_elem_spirv_type(in_ssbo->format);
        const bool is_float = (etype == "%f32");
        const std::string add_op = is_float ? "OpFAdd" : "OpIAdd";
        const std::string sub_op = is_float ? "OpFSub" : "OpISub";
        const std::string mul_op = is_float ? "OpFMul" : "OpIMul";
        const std::string in_name = in_ssbo->name;
        const std::string out_name = out_ssbo->name;

        std::string o;
        o += "%main  = OpFunction %void None %voidfn\n";
        o += "%entry = OpLabel\n";
        o += "%gid3  = OpLoad %v3u32 %gid_var\n";
        o += "%ix    = OpCompositeExtract %u32 %gid3 0\n";
        o += "%iy    = OpCompositeExtract %u32 %gid3 1\n\n";

        o += "%ppc_width  = OpAccessChain %ppc_u32 %pc %c0u\n";
        o += "%pc_width   = OpLoad %u32 %ppc_width\n";
        o += "%ppc_height = OpAccessChain %ppc_u32 %pc %c1u\n";
        o += "%pc_height  = OpLoad %u32 %ppc_height\n\n";

        o += "%oob_x = OpUGreaterThanEqual %bool %ix %pc_width\n";
        o += "%oob_y = OpUGreaterThanEqual %bool %iy %pc_height\n";
        o += "%oob   = OpLogicalOr %bool %oob_x %oob_y\n";
        o += "OpSelectionMerge %main_merge None\n";
        o += "OpBranchConditional %oob %main_merge %stencil_start\n\n";

        o += "%stencil_start = OpLabel\n";
        o += "%w_m1 = OpISub %u32 %pc_width %c1u\n";
        o += "%h_m1 = OpISub %u32 %pc_height %c1u\n\n";

        o += "%i = OpIMul %u32 %iy %pc_width\n";
        o += "%i_flat = OpIAdd %u32 %i %ix\n\n";

        const std::array<std::pair<int, int>, 9> offsets = { { { -1, -1 }, { 0, -1 }, { 1, -1 },
            { -1, 0 }, { 0, 0 }, { 1, 0 },
            { -1, 1 }, { 0, 1 }, { 1, 1 } } };

        std::string center_val;
        std::string running_sum;
        bool sum_started = false;

        for (size_t n = 0; n < offsets.size(); ++n) {
            const auto [dx, dy] = offsets[n];
            const std::string ns = std::to_string(n);

            std::string nx = "%ix";
            if (dx == 1) {
                o += "%nxr" + ns + " = OpIAdd %u32 %ix %c1u\n";
                o += "%oobx" + ns + " = OpUGreaterThan %bool %nxr" + ns + " %w_m1\n";
                o += "%nx" + ns + " = OpSelect %u32 %oobx" + ns + " %w_m1 %nxr" + ns + "\n";
                nx = "%nx" + ns;
            } else if (dx == -1) {
                o += "%z" + ns + " = OpIEqual %bool %ix %c0u\n";
                o += "%nxr" + ns + " = OpISub %u32 %ix %c1u\n";
                o += "%nx" + ns + " = OpSelect %u32 %z" + ns + " %c0u %nxr" + ns + "\n";
                nx = "%nx" + ns;
            }

            std::string ny = "%iy";
            if (dy == 1) {
                o += "%nyr" + ns + " = OpIAdd %u32 %iy %c1u\n";
                o += "%ooby" + ns + " = OpUGreaterThan %bool %nyr" + ns + " %h_m1\n";
                o += "%ny" + ns + " = OpSelect %u32 %ooby" + ns + " %h_m1 %nyr" + ns + "\n";
                ny = "%ny" + ns;
            } else if (dy == -1) {
                o += "%zy" + ns + " = OpIEqual %bool %iy %c0u\n";
                o += "%nyr" + ns + " = OpISub %u32 %iy %c1u\n";
                o += "%ny" + ns + " = OpSelect %u32 %zy" + ns + " %c0u %nyr" + ns + "\n";
                ny = "%ny" + ns;
            }

            o += "%nrow" + ns + " = OpIMul %u32 " + ny + " %pc_width\n";
            o += "%nidx" + ns + " = OpIAdd %u32 %nrow" + ns + " " + nx + "\n";
            o += "%ngep" + ns + " = OpAccessChain %pelem_" + in_name
                + " %buf_" + in_name + " %c0u %nidx" + ns + "\n";
            o += "%nval" + ns + " = OpLoad " + std::string(etype) + " %ngep" + ns + "\n";

            if (dx == 0 && dy == 0) {
                center_val = "%nval" + ns;
                continue;
            }

            if (!sum_started) {
                running_sum = "%nval" + ns;
                sum_started = true;
            } else {
                const std::string next_sum = "%sum" + ns;
                o += next_sum + " = " + add_op + " " + std::string(etype) + " " + running_sum + " %nval" + ns + "\n";
                running_sum = next_sum;
            }
        }
        o += "\n";

        std::string result;
        switch (spec.op) {
        case KernelOp::Add:
            o += "%res = " + add_op + " " + std::string(etype) + " " + center_val + " " + running_sum + "\n";
            result = "%res";
            break;
        case KernelOp::Sub:
            o += "%res = " + sub_op + " " + std::string(etype) + " " + center_val + " " + running_sum + "\n";
            result = "%res";
            break;
        case KernelOp::Multiply:
            o += "%res = " + mul_op + " " + std::string(etype) + " " + center_val + " " + running_sum + "\n";
            result = "%res";
            break;
        case KernelOp::WeightedBlend:
            o += "%ppc_rate  = OpAccessChain %ppc_f32 %pc %c2u\n";
            o += "%pc_rate   = OpLoad %f32 %ppc_rate\n";
            o += "%ppc_wsum  = OpAccessChain %ppc_f32 %pc %c3u\n";
            o += "%pc_wsum   = OpLoad %f32 %ppc_wsum\n";
            o += "%scaled_sum = OpFMul %f32 " + running_sum + " %pc_wsum\n";
            o += "%delta      = OpFSub %f32 %scaled_sum " + center_val + "\n";
            o += "%weighted   = OpFMul %f32 %pc_rate %delta\n";
            o += "%res        = OpFAdd %f32 " + center_val + " %weighted\n";
            result = "%res";
            break;
        default:
            result = running_sum;
            break;
        }
        o += "\n";

        o += "%out_gep = OpAccessChain %pelem_" + out_name
            + " %buf_" + out_name + " %c0u %i_flat\n";
        o += "OpStore %out_gep " + result + "\n";
        o += "OpBranch %main_merge\n\n";

        o += "%main_merge = OpLabel\n";
        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    /**
     * Emit the entry point body for Elementwise/Stencil templates.
     * Loads the index, loads PC fields, loads SSBO elements, applies op, stores.
     */
    std::string emit_elementwise_body(const ShaderSpec& spec)
    {
        std::string o;
        o += "%main  = OpFunction %void None %voidfn\n";
        o += "%entry = OpLabel\n";
        o += "%gid3  = OpLoad %v3u32 %gid_var\n";
        o += "%i     = OpCompositeExtract %u32 %gid3 0\n\n";

        for (size_t fi = 0; fi < spec.pc_fields.size(); ++fi) {
            const auto& f = spec.pc_fields[fi];
            const std::string_view pptr = (f.format == Kakshya::GpuDataFormat::UINT32)
                ? "%ppc_u32"
                : (f.format == Kakshya::GpuDataFormat::INT32 ? "%ppc_i32" : "%ppc_f32");
            const std::string_view ld_type = ssbo_elem_spirv_type(f.format);
            o += "%ppc_" + f.name + " = OpAccessChain " + std::string(pptr)
                + " %pc %c" + std::to_string(fi) + "u\n";
            o += "%pc_" + f.name + " = OpLoad " + std::string(ld_type)
                + " %ppc_" + f.name + "\n";
        }
        o += "\n";

        std::vector<const BindingSlot*> ssbos;
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::TEXTURE_2D
                || b.modality == Kakshya::DataModality::IMAGE_2D)
                continue;
            ssbos.push_back(&b);
        }

        Kakshya::GpuDataFormat primary_fmt = Kakshya::GpuDataFormat::FLOAT32;
        for (const auto* b : ssbos) {
            if (b->direction != BindingDirection::Output) {
                primary_fmt = b->format;
                break;
            }
        }
        const std::string_view etype = ssbo_elem_spirv_type(primary_fmt);
        const uint32_t ncomp = ssbo_elem_components(primary_fmt);
        const bool is_vector = (ncomp > 1);

        for (const auto* b : ssbos) {
            o += "%gep_" + b->name + " = OpAccessChain %pelem_" + b->name
                + " %buf_" + b->name + " %c0u %i\n";
            if (b->direction != BindingDirection::Output) {
                o += "%val_" + b->name + " = OpLoad " + std::string(etype)
                    + " %gep_" + b->name + "\n";
            }
        }
        o += "\n";

        auto pc_operand = [&](const std::string& field_name) -> std::string {
            if (!is_vector)
                return "%pc_" + field_name;
            const std::string splat = "%spc_" + field_name;
            std::string construct = splat + " = OpCompositeConstruct "
                + std::string(etype);
            const std::string scalar = " %pc_" + field_name;
            for (uint32_t c = 0; c < ncomp; ++c)
                construct += scalar;
            o += construct + "\n";
            return splat;
        };

        const std::string v0 = ssbos.empty() ? "" : ("%val_" + ssbos[0]->name);
        const std::string v1 = ssbos.size() > 1 ? ("%val_" + ssbos[1]->name) : "";
        const std::string p0 = spec.pc_fields.empty() ? ""
                                                      : pc_operand(spec.pc_fields[0].name);
        const std::string p1 = spec.pc_fields.size() > 1
            ? pc_operand(spec.pc_fields[1].name)
            : "";

        std::string result;
        const std::string et = std::string(etype);
        switch (spec.op) {
        case KernelOp::Scale:
            if (is_vector) {
                o += "%res = OpVectorTimesScalar " + et + " " + v0
                    + " %pc_" + spec.pc_fields[0].name + "\n";
            } else {
                o += "%res = OpFMul " + et + " " + v0 + " " + p0 + "\n";
            }

            result = "%res";
            break;
        case KernelOp::ScaleOffset:
            if (is_vector) {
                o += "%scaled = OpVectorTimesScalar " + et + " " + v0
                    + " %pc_" + spec.pc_fields[0].name + "\n";
                o += "%res = OpFAdd " + et + " %scaled " + p1 + "\n";
            } else {
                o += "%mul = OpFMul " + et + " " + v0 + " " + p0 + "\n";
                o += "%res = OpFAdd " + et + " %mul " + p1 + "\n";
            }

            result = "%res";
            break;
        case KernelOp::Offset:
            o += "%res = OpFAdd " + et + " " + v0 + " " + p0 + "\n";
            result = "%res";
            break;
        case KernelOp::Clip:
            o += "%res = OpExtInst " + et + " %glsl FClamp " + v0
                + " " + p0 + " " + p1 + "\n";
            result = "%res";
            break;
        case KernelOp::Abs:
            o += "%res = OpExtInst " + et + " %glsl FAbs " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Negate:
            o += "%res = OpFNegate " + et + " " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Add:
            o += "%res = OpFAdd " + et + " " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::Multiply:
            o += "%res = OpFMul " + et + " " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::Mix:
            o += "%dlt = OpFSub " + et + " " + v1 + " " + v0 + "\n";
            o += "%scl = OpFMul " + et + " %dlt " + p0 + "\n";
            o += "%res = OpFAdd " + et + " " + v0 + " %scl\n";
            result = "%res";
            break;
        case KernelOp::Sub:
            o += "%res = OpFSub " + et + " " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::Fma:
            o += "%res = OpExtInst " + et + " %glsl Fma " + v0 + " " + p0 + " " + p1 + "\n";
            result = "%res";
            break;
        case KernelOp::Floor:
            o += "%res = OpExtInst " + et + " %glsl Floor " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Ceil:
            o += "%res = OpExtInst " + et + " %glsl Ceil " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Round:
            o += "%res = OpExtInst " + et + " %glsl Round " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Trunc:
            o += "%res = OpExtInst " + et + " %glsl Trunc " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Fract:
            o += "%res = OpExtInst " + et + " %glsl Fract " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Sqrt:
            o += "%res = OpExtInst " + et + " %glsl Sqrt " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::InverseSqrt:
            o += "%res = OpExtInst " + et + " %glsl InverseSqrt " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Sin:
            o += "%res = OpExtInst " + et + " %glsl Sin " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Cos:
            o += "%res = OpExtInst " + et + " %glsl Cos " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Tan:
            o += "%res = OpExtInst " + et + " %glsl Tan " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Asin:
            o += "%res = OpExtInst " + et + " %glsl Asin " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Acos:
            o += "%res = OpExtInst " + et + " %glsl Acos " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Atan:
            o += "%res = OpExtInst " + et + " %glsl Atan " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Sinh:
            o += "%res = OpExtInst " + et + " %glsl Sinh " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Cosh:
            o += "%res = OpExtInst " + et + " %glsl Cosh " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Tanh:
            o += "%res = OpExtInst " + et + " %glsl Tanh " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Exp:
            o += "%res = OpExtInst " + et + " %glsl Exp " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Exp2:
            o += "%res = OpExtInst " + et + " %glsl Exp2 " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Log:
            o += "%res = OpExtInst " + et + " %glsl Log " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Log2:
            o += "%res = OpExtInst " + et + " %glsl Log2 " + v0 + "\n";
            result = "%res";
            break;
        case KernelOp::Pow:
            o += "%res = OpExtInst " + et + " %glsl Pow " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::Atan2:
            o += "%res = OpExtInst " + et + " %glsl Atan2 " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::Min:
            o += "%res = OpExtInst " + et + " %glsl FMin " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::MaxTwo:
            o += "%res = OpExtInst " + et + " %glsl FMax " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::Step:
            o += "%res = OpExtInst " + et + " %glsl Step " + v0 + " " + v1 + "\n";
            result = "%res";
            break;
        case KernelOp::SmoothStep:
            o += "%res = OpExtInst " + et + " %glsl SmoothStep " + v0 + " " + v1 + " " + p0 + "\n";
            result = "%res";
            break;
        case KernelOp::IndexScale: {
            o += "%i_f32 = OpConvertUToF %f32 %i\n";
            o += "%res = OpFMul " + et + " " + v0 + " %i_f32\n";
            result = "%res";
            break;
        }
        case KernelOp::CompareGE: {
            Kakshya::GpuDataFormat out_fmt = primary_fmt;
            uint32_t out_ncomp = ncomp;
            for (const auto* b : ssbos) {
                if (b->direction == BindingDirection::Output) {
                    out_fmt = b->format;
                    out_ncomp = ssbo_elem_components(out_fmt);
                    break;
                }
            }
            const std::string_view out_etype = ssbo_elem_spirv_type(out_fmt);

            std::string cmp_lhs = v0;
            if (is_vector) {
                o += "%cmp_scalar = OpCompositeExtract %f32 " + v0 + " 0\n";
                cmp_lhs = "%cmp_scalar";
            } else if (etype != "%f32") {
                o += "%cmp_lhs_f = OpConvertUToF %f32 " + v0 + "\n";
                cmp_lhs = "%cmp_lhs_f";
            }

            const bool has_threshold = !spec.pc_fields.empty();
            std::string threshold_f;
            if (has_threshold) {
                threshold_f = p0;
            } else {
                o += "%cmp_zero_u = OpConvertUToF %f32 %c0u\n";
                threshold_f = "%cmp_zero_u";
            }

            o += "%cmp = OpFOrdGreaterThanEqual %bool " + cmp_lhs + " " + threshold_f + "\n";
            o += "%cmp_one_f = OpConvertUToF %f32 %c1u\n";
            o += "%cmp_zero_f = OpConvertUToF %f32 %c0u\n";
            o += "%cmp_scaled = OpSelect %f32 %cmp %cmp_one_f %cmp_zero_f\n";

            if (out_ncomp > 1) {
                o += "%res = OpCompositeConstruct " + std::string(out_etype);
                for (uint32_t c = 0; c < out_ncomp; ++c)
                    o += " %cmp_scaled";
                o += "\n";
            } else if (out_etype != "%f32") {
                o += "%res = OpConvertFToU " + std::string(out_etype) + " %cmp_scaled\n";
            } else {
                o += "%res = OpCopyObject %f32 %cmp_scaled\n";
            }
            result = "%res";
            break;
        }
        default:
            for (const auto* b : ssbos) {
                if (b->direction == BindingDirection::Output && b->format != primary_fmt)
                    return {};
            }
            o += "%res = OpCopyObject " + et + " " + v0 + "\n";
            result = "%res";
            break;
        }
        o += "\n";

        for (const auto* b : ssbos) {
            if (b->direction == BindingDirection::Input)
                continue;
            o += "OpStore %gep_" + b->name + " " + result + "\n";
        }

        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    std::string emit_reduction_body(const ShaderSpec& spec)
    {
        const uint32_t local = spec.workgroup_size[0];
        const std::string ls = std::to_string(local);
        const bool is_max = (spec.op == KernelOp::Max);
        const auto& b0 = spec.bindings.front();

        std::string o;
        o += "%main    = OpFunction %void None %voidfn\n";
        o += "%entry   = OpLabel\n";

        o += "%gid3    = OpLoad %v3u32 %gid_var\n";
        o += "%i       = OpCompositeExtract %u32 %gid3 0\n";
        o += "%lid3    = OpLoad %v3u32 %lid_var\n";
        o += "%lid     = OpCompositeExtract %u32 %lid3 0\n\n";

        o += "%gep_in  = OpAccessChain %pelem_" + b0.name
            + " %buf_" + b0.name + " %c0u %i\n";
        o += "%elem    = OpLoad %f32 %gep_in\n";
        o += "%pgsh    = OpAccessChain %psh_f32 %shared_a %lid\n";
        o += "OpStore %pgsh %elem\n";
        o += "OpControlBarrier %c2u %c2u %c264u\n\n";

        o += "%s_init  = OpShiftRightLogical %u32 %c" + ls + "u %c1u\n";
        o += "OpBranch %loop_hdr\n\n";

        o += "%loop_hdr = OpLabel\n";
        o += "%stride  = OpPhi %u32 %s_init %entry %s_next %loop_cont\n";
        o += "OpLoopMerge %loop_merge %loop_cont None\n";
        o += "OpBranch %loop_body\n\n";

        o += "%loop_body = OpLabel\n";
        o += "%active  = OpULessThan %bool %lid %stride\n";
        o += "OpSelectionMerge %sel_merge None\n";
        o += "OpBranchConditional %active %do_op %sel_merge\n\n";

        o += "%do_op   = OpLabel\n";
        o += "%pgsh_a  = OpAccessChain %psh_f32 %shared_a %lid\n";
        o += "%a       = OpLoad %f32 %pgsh_a\n";
        o += "%lid_b   = OpIAdd %u32 %lid %stride\n";
        o += "%pgsh_b  = OpAccessChain %psh_f32 %shared_a %lid_b\n";
        o += "%b       = OpLoad %f32 %pgsh_b\n";

        if (is_max) {
            o += "%combined = OpExtInst %f32 %glsl FMax %a %b\n";
        } else {
            o += "%combined = OpFAdd %f32 %a %b\n";
        }

        o += "OpStore %pgsh_a %combined\n";
        o += "OpBranch %sel_merge\n\n";

        o += "%sel_merge = OpLabel\n";
        o += "OpBranch %loop_cont\n\n";

        o += "%loop_cont = OpLabel\n";
        o += "OpControlBarrier %c2u %c2u %c264u\n";
        o += "%s_next  = OpShiftRightLogical %u32 %stride %c1u\n";
        o += "%done    = OpIEqual %bool %s_next %c0u\n";
        o += "OpBranchConditional %done %loop_merge %loop_hdr\n\n";

        o += "%loop_merge = OpLabel\n";
        o += "%is_zero = OpIEqual %bool %lid %c0u\n";
        o += "OpSelectionMerge %write_merge None\n";
        o += "OpBranchConditional %is_zero %do_write %write_merge\n\n";

        o += "%do_write = OpLabel\n";
        o += "%result  = OpLoad %f32 %pgsh\n";
        o += "%gep_out = OpAccessChain %pelem_" + b0.name
            + " %buf_" + b0.name + " %c0u %c0u\n";
        o += "OpStore %gep_out %result\n";
        o += "OpBranch %write_merge\n\n";

        o += "%write_merge = OpLabel\n";
        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    /**
     * @brief Emit the entry point body for the Scan template (inclusive
     *        prefix sum over one InOut SSBO).
     *
     * Double-buffered Hillis-Steele scan in workgroup shared memory:
     * log2(local_size) fixed passes, unrolled at generation time, each pass
     * reading exclusively from one shared array and writing exclusively to
     * the other, so no lane can read a value another lane has already
     * overwritten in the same pass. Strides are derived via successive
     * OpShiftLeftLogical on %c1u rather than emitting a fresh OpConstant
     * per pass, since a literal-valued constant can collide with an
     * existing constant of the same value already declared elsewhere in
     * the module.
     *
     * @param spec ShaderSpec with tmpl == KernelTemplate::Scan and exactly
     *             one InOut FLOAT32 SSBO binding.
     * @return SPIR-V function body text for %main.
     */
    std::string emit_scan_body(const ShaderSpec& spec)
    {
        const uint32_t local = spec.workgroup_size[0];
        const auto log2_local = static_cast<uint32_t>(std::log2(static_cast<double>(local)));
        const auto& b0 = spec.bindings.front();

        std::string o;
        o += "%main    = OpFunction %void None %voidfn\n";
        o += "%entry   = OpLabel\n";

        o += "%gid3    = OpLoad %v3u32 %gid_var\n";
        o += "%i       = OpCompositeExtract %u32 %gid3 0\n";
        o += "%lid3    = OpLoad %v3u32 %lid_var\n";
        o += "%lid     = OpCompositeExtract %u32 %lid3 0\n\n";

        o += "%gep_in  = OpAccessChain %pelem_" + b0.name
            + " %buf_" + b0.name + " %c0u %i\n";
        o += "%elem    = OpLoad %f32 %gep_in\n";
        o += "%pgsh0   = OpAccessChain %psh_f32 %shared_a %lid\n";
        o += "OpStore %pgsh0 %elem\n";
        o += "OpControlBarrier %c2u %c2u %c264u\n\n";

        std::string read_buf = "%shared_a";
        std::string write_buf = "%shared_b";
        std::string stride_val = "%c1u";

        for (uint32_t pass = 0; pass < log2_local; ++pass) {
            const std::string ps = std::to_string(pass);

            o += "%has_left_" + ps + " = OpUGreaterThanEqual %bool %lid " + stride_val + "\n";
            o += "OpSelectionMerge %scan_merge_" + ps + " None\n";
            o += "OpBranchConditional %has_left_" + ps + " %scan_add_" + ps + " %scan_copy_" + ps + "\n\n";

            o += "%scan_add_" + ps + " = OpLabel\n";
            o += "%self_ptr_" + ps + " = OpAccessChain %psh_f32 " + read_buf + " %lid\n";
            o += "%self_val_" + ps + " = OpLoad %f32 %self_ptr_" + ps + "\n";
            o += "%left_idx_" + ps + " = OpISub %u32 %lid " + stride_val + "\n";
            o += "%left_ptr_" + ps + " = OpAccessChain %psh_f32 " + read_buf + " %left_idx_" + ps + "\n";
            o += "%left_val_" + ps + " = OpLoad %f32 %left_ptr_" + ps + "\n";
            o += "%sum_" + ps + " = OpFAdd %f32 %self_val_" + ps + " %left_val_" + ps + "\n";
            o += "%wptr_add_" + ps + " = OpAccessChain %psh_f32 " + write_buf + " %lid\n";
            o += "OpStore %wptr_add_" + ps + " %sum_" + ps + "\n";
            o += "OpBranch %scan_merge_" + ps + "\n\n";

            o += "%scan_copy_" + ps + " = OpLabel\n";
            o += "%pass_ptr_" + ps + " = OpAccessChain %psh_f32 " + read_buf + " %lid\n";
            o += "%pass_val_" + ps + " = OpLoad %f32 %pass_ptr_" + ps + "\n";
            o += "%wptr_copy_" + ps + " = OpAccessChain %psh_f32 " + write_buf + " %lid\n";
            o += "OpStore %wptr_copy_" + ps + " %pass_val_" + ps + "\n";
            o += "OpBranch %scan_merge_" + ps + "\n\n";

            o += "%scan_merge_" + ps + " = OpLabel\n";
            o += "OpControlBarrier %c2u %c2u %c264u\n\n";

            std::swap(read_buf, write_buf);

            if (pass + 1 < log2_local) {
                const std::string next_stride = "%stride_next_" + ps;
                o += next_stride + " = OpShiftLeftLogical %u32 " + stride_val + " %c1u\n";
                stride_val = next_stride;
            }
        }

        o += "%final_ptr = OpAccessChain %psh_f32 " + read_buf + " %lid\n";
        o += "%final_val = OpLoad %f32 %final_ptr\n";
        o += "%gep_out = OpAccessChain %pelem_" + b0.name
            + " %buf_" + b0.name + " %c0u %i\n";
        o += "OpStore %gep_out %final_val\n";

        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    std::string emit_max_index_body(const ShaderSpec& spec)
    {
        const uint32_t local = spec.workgroup_size[0];
        const std::string ls = std::to_string(local);
        const auto& b0 = spec.bindings[0];
        const auto& b1 = spec.bindings[1];

        std::string o;
        o += "%main    = OpFunction %void None %voidfn\n";
        o += "%entry   = OpLabel\n";

        o += "%gid3    = OpLoad %v3u32 %gid_var\n";
        o += "%i       = OpCompositeExtract %u32 %gid3 0\n";
        o += "%lid3    = OpLoad %v3u32 %lid_var\n";
        o += "%lid     = OpCompositeExtract %u32 %lid3 0\n\n";

        o += "%gep_in  = OpAccessChain %pelem_" + b0.name
            + " %buf_" + b0.name + " %c0u %i\n";
        o += "%elem    = OpLoad %f32 %gep_in\n";
        o += "%pgsh    = OpAccessChain %psh_f32 %shared_a %lid\n";
        o += "OpStore %pgsh %elem\n";
        o += "%pgidx   = OpAccessChain %psh_u32 %shared_idx %lid\n";
        o += "OpStore %pgidx %lid\n";
        o += "OpControlBarrier %c2u %c2u %c264u\n\n";

        o += "%s_init  = OpShiftRightLogical %u32 %c" + ls + "u %c1u\n";
        o += "OpBranch %loop_hdr\n\n";

        o += "%loop_hdr = OpLabel\n";
        o += "%stride  = OpPhi %u32 %s_init %entry %s_next %loop_cont\n";
        o += "OpLoopMerge %loop_merge %loop_cont None\n";
        o += "OpBranch %loop_body\n\n";

        o += "%loop_body = OpLabel\n";
        o += "%active  = OpULessThan %bool %lid %stride\n";
        o += "OpSelectionMerge %sel_merge None\n";
        o += "OpBranchConditional %active %do_op %sel_merge\n\n";

        o += "%do_op   = OpLabel\n";
        o += "%pgsh_a  = OpAccessChain %psh_f32 %shared_a %lid\n";
        o += "%a       = OpLoad %f32 %pgsh_a\n";
        o += "%lid_b   = OpIAdd %u32 %lid %stride\n";
        o += "%pgsh_b  = OpAccessChain %psh_f32 %shared_a %lid_b\n";
        o += "%b       = OpLoad %f32 %pgsh_b\n";
        o += "%pgidx_a = OpAccessChain %psh_u32 %shared_idx %lid\n";
        o += "%idx_a   = OpLoad %u32 %pgidx_a\n";
        o += "%pgidx_b = OpAccessChain %psh_u32 %shared_idx %lid_b\n";
        o += "%idx_b   = OpLoad %u32 %pgidx_b\n";
        o += "%b_wins  = OpFOrdGreaterThan %bool %b %a\n";
        o += "%combined = OpSelect %f32 %b_wins %b %a\n";
        o += "%combined_idx = OpSelect %u32 %b_wins %idx_b %idx_a\n";
        o += "OpStore %pgsh_a %combined\n";
        o += "OpStore %pgidx_a %combined_idx\n";
        o += "OpBranch %sel_merge\n\n";

        o += "%sel_merge = OpLabel\n";
        o += "OpBranch %loop_cont\n\n";

        o += "%loop_cont = OpLabel\n";
        o += "OpControlBarrier %c2u %c2u %c264u\n";
        o += "%s_next  = OpShiftRightLogical %u32 %stride %c1u\n";
        o += "%done    = OpIEqual %bool %s_next %c0u\n";
        o += "OpBranchConditional %done %loop_merge %loop_hdr\n\n";

        o += "%loop_merge = OpLabel\n";
        o += "%is_zero = OpIEqual %bool %lid %c0u\n";
        o += "OpSelectionMerge %write_merge None\n";
        o += "OpBranchConditional %is_zero %do_write %write_merge\n\n";

        o += "%do_write = OpLabel\n";
        o += "%result_v = OpLoad %f32 %pgsh\n";
        o += "%result_i = OpLoad %u32 %pgidx\n";
        o += "%gep_out_v = OpAccessChain %pelem_" + b0.name
            + " %buf_" + b0.name + " %c0u %c0u\n";
        o += "OpStore %gep_out_v %result_v\n";
        o += "%gep_out_i = OpAccessChain %pelem_" + b1.name
            + " %buf_" + b1.name + " %c0u %c0u\n";
        o += "OpStore %gep_out_i %result_i\n";
        o += "OpBranch %write_merge\n\n";

        o += "%write_merge = OpLabel\n";
        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    /**
     * Emit the entry point body for specs whose bindings include IMAGE_2D slots.
     *
     * Assumes workgroup_size is {8, 8, 1} or any 2D shape. GlobalInvocationId
     * x/y components are used as the texel coordinate. One output IMAGE_2D
     * binding is required. PC fields provide float operands identical to the
     * SSBO elementwise path. The op is applied per-channel on the rgba vec4
     * loaded from the first input IMAGE_2D, or on a zero vec4 if no input image
     * is declared.
     */
    std::string emit_image_body(const ShaderSpec& spec)
    {
        const BindingSlot* img_out = nullptr;
        std::vector<const BindingSlot*> img_inputs;
        for (const auto& b : spec.bindings) {
            if (b.modality != Kakshya::DataModality::IMAGE_2D)
                continue;
            if (b.direction == BindingDirection::Output && !img_out) {
                img_out = &b;
            } else if (b.direction != BindingDirection::Output) {
                img_inputs.push_back(&b);
            }
        }

        std::string o;
        o += "%main  = OpFunction %void None %voidfn\n";
        o += "%entry = OpLabel\n";
        o += "%gid3  = OpLoad %v3u32 %gid_var\n";
        o += "%ix    = OpCompositeExtract %u32 %gid3 0\n";
        o += "%iy    = OpCompositeExtract %u32 %gid3 1\n";
        o += "%six   = OpBitcast %i32 %ix\n";
        o += "%siy   = OpBitcast %i32 %iy\n";
        o += "%coord = OpCompositeConstruct %v2i32 %six %siy\n\n";

        if (img_out)
            o += "%img_out_val = OpLoad %img2d_t %img_" + std::string(img_out->name) + "\n";
        for (size_t ii = 0; ii < img_inputs.size(); ++ii)
            o += "%img_in_val" + std::to_string(ii) + " = OpLoad %img2d_t %img_" + img_inputs[ii]->name + "\n";
        o += "\n";

        for (size_t fi = 0; fi < spec.pc_fields.size(); ++fi) {
            const auto& f = spec.pc_fields[fi];
            o += "%ppc_" + f.name + " = OpAccessChain %ppc_f32 %pc %c"
                + std::to_string(fi) + "u\n";
            o += "%pc_" + f.name + " = OpLoad %f32 %ppc_" + f.name + "\n";
        }
        if (!spec.pc_fields.empty())
            o += "\n";

        std::vector<const BindingSlot*> tex_inputs;
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::TEXTURE_2D)
                tex_inputs.push_back(&b);
        }

        if (!tex_inputs.empty()) {
            const std::string pw = spec.pc_fields.size() > 0
                ? ("%pc_" + spec.pc_fields[0].name)
                : "%lod_zero";
            const std::string ph = spec.pc_fields.size() > 1
                ? ("%pc_" + spec.pc_fields[1].name)
                : "%lod_zero";
            o += "%fix = OpConvertUToF %f32 %ix\n";
            o += "%fiy = OpConvertUToF %f32 %iy\n";
            o += "%u   = OpFDiv %f32 %fix " + pw + "\n";
            o += "%v   = OpFDiv %f32 %fiy " + ph + "\n";
            o += "%uv  = OpCompositeConstruct %v2f32 %u %v\n\n";

            for (size_t ti = 0; ti < tex_inputs.size(); ++ti) {
                const std::string idx = std::to_string(img_inputs.size() + ti);
                o += "%simg_" + tex_inputs[ti]->name
                    + " = OpLoad %simgc_t %tex_" + tex_inputs[ti]->name + "\n";
                o += "%raw_in" + idx + " = OpImageSampleExplicitLod %v4f32 %simg_"
                    + tex_inputs[ti]->name + " %uv Lod %lod_zero\n";
            }
            o += "\n";
        }

        for (size_t ii = 0; ii < img_inputs.size(); ++ii) {
            const std::string idx = std::to_string(ii);
            o += "%raw_in" + idx + " = OpImageRead %v4f32 %img_in_val" + idx + " %coord\n";
        }
        if (img_inputs.empty()) {
            o += "%raw_in0 = OpCompositeConstruct %v4f32 %img_czero %img_czero"
                 " %img_czero %img_czero\n";
        }
        o += "\n";

        o += "%ch0_r = OpCompositeExtract %f32 %raw_in0 0\n";
        o += "%ch0_g = OpCompositeExtract %f32 %raw_in0 1\n";
        o += "%ch0_b = OpCompositeExtract %f32 %raw_in0 2\n";
        o += "%ch0_a = OpCompositeExtract %f32 %raw_in0 3\n";

        const bool has_second = img_inputs.size() > 1
            || (!img_inputs.empty() && !tex_inputs.empty())
            || tex_inputs.size() > 1;

        const std::string second_idx = img_inputs.size() > 1
            ? "1"
            : (!tex_inputs.empty() ? std::to_string(img_inputs.size()) : "");

        if (has_second && !second_idx.empty()) {
            o += "%ch1_r = OpCompositeExtract %f32 %raw_in" + second_idx + " 0\n";
            o += "%ch1_g = OpCompositeExtract %f32 %raw_in" + second_idx + " 1\n";
            o += "%ch1_b = OpCompositeExtract %f32 %raw_in" + second_idx + " 2\n";
            o += "%ch1_a = OpCompositeExtract %f32 %raw_in" + second_idx + " 3\n";
        }
        o += "\n";

        const std::string p0 = spec.pc_fields.empty()
            ? ""
            : ("%pc_" + spec.pc_fields[0].name);
        const std::string p1 = spec.pc_fields.size() > 1
            ? ("%pc_" + spec.pc_fields[1].name)
            : "";

        if (spec.op == KernelOp::ChannelDot) {
            const std::string& wr = "%pc_" + spec.pc_fields[0].name;
            const std::string& wg = spec.pc_fields.size() > 1 ? "%pc_" + spec.pc_fields[1].name : "%img_czero";
            const std::string& wb = spec.pc_fields.size() > 2 ? "%pc_" + spec.pc_fields[2].name : "%img_czero";
            const std::string& wa = spec.pc_fields.size() > 3 ? "%pc_" + spec.pc_fields[3].name : "%img_czero";
            o += "%dot_r   = OpFMul %f32 %ch0_r " + wr + "\n";
            o += "%dot_g   = OpFMul %f32 %ch0_g " + wg + "\n";
            o += "%dot_b   = OpFMul %f32 %ch0_b " + wb + "\n";
            o += "%dot_a   = OpFMul %f32 %ch0_a " + wa + "\n";
            o += "%dot_rg  = OpFAdd %f32 %dot_r %dot_g\n";
            o += "%dot_rgb = OpFAdd %f32 %dot_rg %dot_b\n";
            o += "%dot_val = OpFAdd %f32 %dot_rgb %dot_a\n";
            o += "%out_vec = OpCompositeConstruct %v4f32 %dot_val %dot_val %dot_val %dot_val\n";
            if (img_out)
                o += "OpImageWrite %img_out_val %coord %out_vec\n";
            o += "OpReturn\n";
            o += "OpFunctionEnd\n";
            return o;
        }

        if (spec.op == KernelOp::ChannelReplicate) {
            o += "%out_vec = OpCompositeConstruct %v4f32 %ch0_r %ch0_r %ch0_r %img_cone\n";
            if (img_out)
                o += "OpImageWrite %img_out_val %coord %out_vec\n";
            o += "OpReturn\n";
            o += "OpFunctionEnd\n";
            return o;
        }

        auto emit_channel_op = [&](
                                   const std::string& c0, const std::string& c1,
                                   const std::string& suffix) {
            switch (spec.op) {
            case KernelOp::Scale:
                o += "%res_" + suffix + " = OpFMul %f32 " + c0 + " " + p0 + "\n";
                break;
            case KernelOp::ScaleOffset:
                o += "%mul_" + suffix + " = OpFMul %f32 " + c0 + " " + p0 + "\n";
                o += "%res_" + suffix + " = OpFAdd %f32 %mul_" + suffix + " " + p1 + "\n";
                break;
            case KernelOp::Offset:
                o += "%res_" + suffix + " = OpFAdd %f32 " + c0 + " " + p0 + "\n";
                break;
            case KernelOp::Clip:
                o += "%res_" + suffix + " = OpExtInst %f32 %glsl FClamp "
                    + c0 + " " + p0 + " " + p1 + "\n";
                break;
            case KernelOp::Abs:
                o += "%res_" + suffix + " = OpExtInst %f32 %glsl FAbs " + c0 + "\n";
                break;
            case KernelOp::Negate:
                o += "%res_" + suffix + " = OpFNegate %f32 " + c0 + "\n";
                break;
            case KernelOp::Add:
                o += "%res_" + suffix + " = OpFAdd %f32 " + c0 + " " + c1 + "\n";
                break;
            case KernelOp::Multiply:
                o += "%res_" + suffix + " = OpFMul %f32 " + c0 + " " + c1 + "\n";
                break;
            case KernelOp::Mix:
                o += "%res_" + suffix + " = OpExtInst %f32 %glsl FMix "
                    + c0 + " " + c1 + " " + p0 + "\n";
                break;
            case KernelOp::Sub:
                o += "%res_" + suffix + " = OpFSub %f32 " + c0 + " " + c1 + "\n";
                break;
            case KernelOp::CompareGE:
                o += "%cmp_" + suffix + " = OpFOrdGreaterThanEqual %bool " + c0 + " " + p0 + "\n";
                o += "%res_" + suffix + " = OpSelect %f32 %cmp_" + suffix + " %img_cone %img_czero\n";
                break;
            case KernelOp::CompareGEPreserve:
                o += "%cmp_" + suffix + " = OpFOrdGreaterThanEqual %bool " + c0 + " " + p0 + "\n";
                o += "%res_" + suffix + " = OpSelect %f32 %cmp_" + suffix + " " + p1 + " " + c0 + "\n";
                break;
            default:
                o += "%res_" + suffix + " = OpCopyObject %f32 " + c0 + "\n";
                break;
            }
        };

        const std::string zero = "%img_czero";
        const std::string c1r = has_second ? "%ch1_r" : zero;
        const std::string c1g = has_second ? "%ch1_g" : zero;
        const std::string c1b = has_second ? "%ch1_b" : zero;
        const std::string c1a = has_second ? "%ch1_a" : zero;

        emit_channel_op("%ch0_r", c1r, "r");
        emit_channel_op("%ch0_g", c1g, "g");
        emit_channel_op("%ch0_b", c1b, "b");
        emit_channel_op("%ch0_a", c1a, "a");
        o += "\n";

        o += "%out_vec = OpCompositeConstruct %v4f32 %res_r %res_g %res_b %res_a\n";
        if (img_out)
            o += "OpImageWrite %img_out_val %coord %out_vec\n";

        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    /**
     * Emit the entry point body for BitonicSort template.
     * Loads the index, loads PC fields, loads SSBO elements, applies op, stores.
     */
    std::string emit_bitonic_body(const ShaderSpec& spec)
    {
        const auto& bkeys = spec.bindings[0];
        const auto& bidx = spec.bindings[1];

        const std::string ktype(ssbo_elem_spirv_type(bkeys.format));
        const std::string itype(ssbo_elem_spirv_type(bidx.format));

        std::string o;
        o += "%main           = OpFunction %void None %voidfn\n";
        o += "%entry          = OpLabel\n";
        o += "%gid3           = OpLoad %v3u32 %gid_var\n";
        o += "%i              = OpCompositeExtract %u32 %gid3 0\n\n";

        o += "%ppc_stage      = OpAccessChain %ppc_u32 %pc %c0u\n";
        o += "%stage          = OpLoad %u32 %ppc_stage\n";
        o += "%ppc_pass       = OpAccessChain %ppc_u32 %pc %c1u\n";
        o += "%pass           = OpLoad %u32 %ppc_pass\n";
        o += "%ppc_count      = OpAccessChain %ppc_u32 %pc %c2u\n";
        o += "%count          = OpLoad %u32 %ppc_count\n";
        o += "%ppc_desc       = OpAccessChain %ppc_u32 %pc %c3u\n";
        o += "%descending     = OpLoad %u32 %ppc_desc\n\n";

        o += "%c1u_shift      = OpShiftLeftLogical %u32 %c1u %pass\n";
        o += "%partner        = OpBitwiseXor %u32 %i %c1u_shift\n\n";

        o += "%partner_le_i   = OpULessThanEqual %bool %partner %i\n";
        o += "%i_oob          = OpUGreaterThanEqual %bool %i %count\n";
        o += "%p_oob          = OpUGreaterThanEqual %bool %partner %count\n";
        o += "%oob_raw        = OpLogicalOr %bool %i_oob %p_oob\n";
        o += "%skip           = OpLogicalOr %bool %partner_le_i %oob_raw\n\n";

        o += "OpSelectionMerge %early_merge None\n";
        o += "OpBranchConditional %skip %early_ret %do_sort\n\n";

        o += "%do_sort        = OpLabel\n";

        o += "%gep_ki         = OpAccessChain %pelem_" + bkeys.name
            + " %buf_" + bkeys.name + " %c0u %i\n";
        o += "%key_i          = OpLoad " + ktype + " %gep_ki\n";
        o += "%gep_kp         = OpAccessChain %pelem_" + bkeys.name
            + " %buf_" + bkeys.name + " %c0u %partner\n";
        o += "%key_p          = OpLoad " + ktype + " %gep_kp\n\n";

        o += "%gep_ii         = OpAccessChain %pelem_" + bidx.name
            + " %buf_" + bidx.name + " %c0u %i\n";
        o += "%idx_i          = OpLoad " + itype + " %gep_ii\n";
        o += "%gep_ip         = OpAccessChain %pelem_" + bidx.name
            + " %buf_" + bidx.name + " %c0u %partner\n";
        o += "%idx_p          = OpLoad " + itype + " %gep_ip\n\n";

        o += "%dir_shift      = OpShiftRightLogical %u32 %i %stage\n";
        o += "%dir_bit        = OpBitwiseAnd %u32 %dir_shift %c1u\n\n";

        if (bkeys.format == Kakshya::GpuDataFormat::VEC2_U32) {
            o += "%ki_lo          = OpCompositeExtract %u32 %key_i 0\n";
            o += "%ki_hi          = OpCompositeExtract %u32 %key_i 1\n";
            o += "%kp_lo          = OpCompositeExtract %u32 %key_p 0\n";
            o += "%kp_hi          = OpCompositeExtract %u32 %key_p 1\n";
            o += "%hi_gt          = OpUGreaterThan %bool %ki_hi %kp_hi\n";
            o += "%hi_eq          = OpIEqual %bool %ki_hi %kp_hi\n";
            o += "%lo_gt          = OpUGreaterThan %bool %ki_lo %kp_lo\n";
            o += "%lo_eq          = OpIEqual %bool %ki_lo %kp_lo\n";
            o += "%idx_gt         = OpUGreaterThan %bool %idx_i %idx_p\n";
            o += "%tie_gt         = OpLogicalAnd %bool %lo_eq %idx_gt\n";
            o += "%lo_or_tie      = OpLogicalOr %bool %lo_gt %tie_gt\n";
            o += "%hi_lo_gt       = OpLogicalAnd %bool %hi_eq %lo_or_tie\n";
            o += "%gt             = OpLogicalOr %bool %hi_gt %hi_lo_gt\n";
        } else {
            o += "%gt             = OpFOrdGreaterThan %bool %key_i %key_p\n";
        }
        o += "%gt_u           = OpSelect %u32 %gt %c1u %c0u\n";
        o += "%xor1           = OpBitwiseXor %u32 %gt_u %dir_bit\n";
        o += "%xor2           = OpBitwiseXor %u32 %xor1 %descending\n";
        o += "%do_swap        = OpINotEqual %bool %xor2 %c0u\n\n";

        o += "%new_ki         = OpSelect " + ktype + " %do_swap %key_p %key_i\n";
        o += "%new_kp         = OpSelect " + ktype + " %do_swap %key_i %key_p\n";
        o += "%new_ii         = OpSelect " + itype + " %do_swap %idx_p %idx_i\n";
        o += "%new_ip         = OpSelect " + itype + " %do_swap %idx_i %idx_p\n\n";

        o += "OpStore %gep_ki %new_ki\n";
        o += "OpStore %gep_kp %new_kp\n";
        o += "OpStore %gep_ii %new_ii\n";
        o += "OpStore %gep_ip %new_ip\n";
        o += "OpBranch %early_merge\n\n";

        o += "%early_ret      = OpLabel\n";
        o += "OpBranch %early_merge\n\n";

        o += "%early_merge    = OpLabel\n";
        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    /**
     * Emit the entry point body for 2D convolution template.
     * Loads the thread coordinates, loads PC fields, loads kernel weights from SSBO,
     * applies convolution to the input image, stores to output image.
     */
    std::string emit_convolve2d_body(const ShaderSpec& spec)
    {
        const BindingSlot* img_out = nullptr;
        const BindingSlot* img_src = nullptr;
        const BindingSlot* kern_ssbo = nullptr;
        for (const auto& b : spec.bindings) {
            if (b.modality == Kakshya::DataModality::IMAGE_2D) {
                if (b.direction == BindingDirection::Output) {
                    img_out = &b;
                } else {
                    img_src = &b;
                }
            } else {
                kern_ssbo = &b;
            }
        }

        std::string o;
        o += "%main  = OpFunction %void None %voidfn\n";
        o += "%entry = OpLabel\n";

        o += "%gid3  = OpLoad %v3u32 %gid_var\n";
        o += "%ix    = OpCompositeExtract %u32 %gid3 0\n";
        o += "%iy    = OpCompositeExtract %u32 %gid3 1\n";

        o += "%ppc_radius = OpAccessChain %ppc_u32 %pc %c0u\n";
        o += "%pc_radius  = OpLoad %u32 %ppc_radius\n";
        o += "%ppc_width  = OpAccessChain %ppc_u32 %pc %c1u\n";
        o += "%pc_width   = OpLoad %u32 %ppc_width\n";
        o += "%ppc_height = OpAccessChain %ppc_u32 %pc %c2u\n";
        o += "%pc_height  = OpLoad %u32 %ppc_height\n";

        o += "%oob_x = OpUGreaterThanEqual %bool %ix %pc_width\n";
        o += "%oob_y = OpUGreaterThanEqual %bool %iy %pc_height\n";
        o += "%oob   = OpLogicalOr %bool %oob_x %oob_y\n";
        o += "OpSelectionMerge %main_merge None\n";
        o += "OpBranchConditional %oob %main_merge %conv_start\n\n";

        o += "%conv_start = OpLabel\n";

        o += "%img_src_val = OpLoad %img2d_t %img_" + std::string(img_src->name) + "\n";
        o += "%img_out_val = OpLoad %img2d_t %img_" + std::string(img_out->name) + "\n";

        o += "%diam  = OpIMul %u32 %pc_radius %c2u\n";
        o += "%diam1 = OpIAdd %u32 %diam %c1u\n";

        o += "%six  = OpBitcast %i32 %ix\n";
        o += "%siy  = OpBitcast %i32 %iy\n";
        o += "%srad = OpBitcast %i32 %pc_radius\n";
        o += "%sw   = OpBitcast %i32 %pc_width\n";
        o += "%sh   = OpBitcast %i32 %pc_height\n";
        o += "%sw_1 = OpISub %i32 %sw %ci1\n";
        o += "%sh_1 = OpISub %i32 %sh %ci1\n";

        o += "%czero4 = OpCompositeConstruct %v4f32 %img_czero %img_czero %img_czero %img_czero\n";

        o += "OpBranch %ky_hdr\n\n";

        o += "%ky_hdr = OpLabel\n";
        o += "%ky_u   = OpPhi %u32 %c0u %conv_start %ky_next %ky_cont\n";
        o += "%acc_ky = OpPhi %v4f32 %czero4 %conv_start %acc_kx_done %ky_cont\n";
        o += "%ky_done = OpUGreaterThanEqual %bool %ky_u %diam1\n";
        o += "OpLoopMerge %ky_merge %ky_cont None\n";
        o += "OpBranchConditional %ky_done %ky_merge %kx_pre\n\n";

        o += "%kx_pre = OpLabel\n";
        o += "%ky_si  = OpBitcast %i32 %ky_u\n";
        o += "%ky_off = OpISub %i32 %ky_si %srad\n";
        o += "%sy_raw = OpIAdd %i32 %siy %ky_off\n";
        o += "%sy_lo  = OpExtInst %i32 %glsl SMax %sy_raw %ci0\n";
        o += "%sy     = OpExtInst %i32 %glsl SMin %sy_lo %sh_1\n";
        o += "OpBranch %kx_hdr\n\n";

        o += "%kx_hdr = OpLabel\n";
        o += "%kx_u   = OpPhi %u32 %c0u %kx_pre %kx_next %kx_cont\n";
        o += "%acc_kx = OpPhi %v4f32 %acc_ky %kx_pre %acc_new %kx_cont\n";
        o += "%kx_done = OpUGreaterThanEqual %bool %kx_u %diam1\n";
        o += "OpLoopMerge %kx_merge %kx_cont None\n";
        o += "OpBranchConditional %kx_done %kx_merge %kx_body\n\n";

        o += "%kx_body = OpLabel\n";
        o += "%kx_si  = OpBitcast %i32 %kx_u\n";
        o += "%kx_off = OpISub %i32 %kx_si %srad\n";
        o += "%sx_raw = OpIAdd %i32 %six %kx_off\n";
        o += "%sx_lo  = OpExtInst %i32 %glsl SMax %sx_raw %ci0\n";
        o += "%sx     = OpExtInst %i32 %glsl SMin %sx_lo %sw_1\n";

        o += "%sc     = OpCompositeConstruct %v2i32 %sx %sy\n";
        o += "%px     = OpImageRead %v4f32 %img_src_val %sc\n";

        o += "%kidx_r = OpIMul %u32 %ky_u %diam1\n";
        o += "%kidx   = OpIAdd %u32 %kidx_r %kx_u\n";
        o += "%k_gep  = OpAccessChain %pelem_" + std::string(kern_ssbo->name)
            + " %buf_" + std::string(kern_ssbo->name) + " %c0u %kidx\n";
        o += "%kw     = OpLoad %f32 %k_gep\n";

        o += "%kw4    = OpCompositeConstruct %v4f32 %kw %kw %kw %kw\n";
        o += "%prod   = OpFMul %v4f32 %px %kw4\n";
        o += "%acc_new = OpFAdd %v4f32 %acc_kx %prod\n";
        o += "OpBranch %kx_cont\n\n";

        o += "%kx_cont = OpLabel\n";
        o += "%kx_next = OpIAdd %u32 %kx_u %c1u\n";
        o += "OpBranch %kx_hdr\n\n";

        o += "%kx_merge = OpLabel\n";
        o += "%acc_kx_done = OpPhi %v4f32 %acc_kx %kx_hdr\n";
        o += "OpBranch %ky_cont\n\n";

        o += "%ky_cont = OpLabel\n";
        o += "%ky_next = OpIAdd %u32 %ky_u %c1u\n";
        o += "OpBranch %ky_hdr\n\n";

        o += "%ky_merge = OpLabel\n";
        o += "%final_acc = OpPhi %v4f32 %acc_ky %ky_hdr\n";

        o += "%out_coord = OpCompositeConstruct %v2i32 %six %siy\n";
        o += "OpImageWrite %img_out_val %out_coord %final_acc\n";
        o += "OpBranch %main_merge\n\n";

        o += "%main_merge = OpLabel\n";
        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

    /**
     * Combine two word-pair doubles held in ids a and b into id result.
     * Sum adds. Max and Min pick the second operand when the order key says so.
     */
    std::string emit_segmented_combine(
        KernelOp op, const std::string& tag, const std::string& a, const std::string& b)
    {
        const std::string result = "%sr_" + tag + "_res";
        std::string o;
        if (op == KernelOp::Sum) {
            o += result + " = OpFunctionCall %v2u32 " + std::string(soft_double_add) + " " + a + " " + b + "\n";
            return o;
        }
        const std::string& first = (op == KernelOp::Max) ? a : b;
        const std::string& second = (op == KernelOp::Max) ? b : a;
        o += "%sr_" + tag + "_lt = OpFunctionCall %bool " + std::string(soft_double_less) + " " + first + " " + second + "\n";
        o += "%sr_" + tag + "_alo = OpCompositeExtract %u32 " + a + " 0\n";
        o += "%sr_" + tag + "_ahi = OpCompositeExtract %u32 " + a + " 1\n";
        o += "%sr_" + tag + "_blo = OpCompositeExtract %u32 " + b + " 0\n";
        o += "%sr_" + tag + "_bhi = OpCompositeExtract %u32 " + b + " 1\n";
        o += "%sr_" + tag + "_lo = OpSelect %u32 %sr_" + tag + "_lt %sr_" + tag + "_blo %sr_" + tag + "_alo\n";
        o += "%sr_" + tag + "_hi = OpSelect %u32 %sr_" + tag + "_lt %sr_" + tag + "_bhi %sr_" + tag + "_ahi\n";
        o += result + " = OpCompositeConstruct %v2u32 %sr_" + tag + "_lo %sr_" + tag + "_hi\n";
        return o;
    }

    /**
     * Emit the globals, soft-double functions and entry point for the
     * SegmentedReduction template.
     *
     * One workgroup reduces one segment of word-pair doubles. Each invocation
     * folds a strided share of the segment into a private accumulator, then a
     * shared-memory tree combines the accumulators and invocation 0 stores the
     * segment result at the workgroup index. Returns an empty string when the
     * spec does not have the template's shape.
     */
    std::string emit_segmented_reduction(const ShaderSpec& spec)
    {
        const uint32_t local = spec.workgroup_size[0];
        const bool combine_ok = spec.op == KernelOp::Sum || spec.op == KernelOp::Max || spec.op == KernelOp::Min;
        const bool shaped = spec.bindings.size() == 2 && spec.pc_fields.size() == 3
            && spec.bindings[0].format == Kakshya::GpuDataFormat::VEC2_U32
            && spec.bindings[1].format == Kakshya::GpuDataFormat::VEC2_U32
            && std::ranges::all_of(spec.pc_fields, [](const PushConstantField& f) {
                   return f.format == Kakshya::GpuDataFormat::UINT32;
               });
        if (!combine_ok || !shaped || local < 2 || (local & (local - 1)) != 0) {
            return {};
        }

        const auto& in = spec.bindings[0];
        const auto& out = spec.bindings[1];
        const std::string ls = std::to_string(local);

        SoftDoubleUse use;
        use.add = spec.op == KernelOp::Sum;
        use.less = spec.op != KernelOp::Sum;
        use.mul = spec.map == ReductionMap::Square;
        const SoftDoubleModule soft = emit_soft_double(use);

        uint32_t identity_hi = 0;
        if (spec.op == KernelOp::Max) {
            identity_hi = 0xFFF00000U;
        } else if (spec.op == KernelOp::Min) {
            identity_hi = 0x7FF80000U;
        }

        const auto push_member = [&](uint32_t member) {
            return "%sr_m" + std::to_string(spec.addressed ? member + 2U : member);
        };
        const auto element = [&](const BindingSlot& binding, uint32_t slot, const std::string& index, const std::string& tag) {
            const std::string pointer = "%sr_" + tag;
            if (!spec.addressed) {
                return pointer + " = OpAccessChain %pelem_" + binding.name + " %buf_" + binding.name + " %c0u " + index + "\n";
            }
            std::string text;
            text += pointer + "_from = OpAccessChain %ppc_v2u32 %pc %sr_m" + std::to_string(slot) + "\n";
            text += pointer + "_base = OpLoad %v2u32 " + pointer + "_from\n";
            text += pointer + "_blo = OpCompositeExtract %u32 " + pointer + "_base 0\n";
            text += pointer + "_bhi = OpCompositeExtract %u32 " + pointer + "_base 1\n";
            text += pointer + "_olo = OpShiftLeftLogical %u32 " + index + " %sr_three\n";
            text += pointer + "_ohi = OpShiftRightLogical %u32 " + index + " %sr_high\n";
            text += pointer + "_lo = OpIAdd %u32 " + pointer + "_blo " + pointer + "_olo\n";
            text += pointer + "_over = OpULessThan %bool " + pointer + "_lo " + pointer + "_blo\n";
            text += pointer + "_carry = OpSelect %u32 " + pointer + "_over %c1u %c0u\n";
            text += pointer + "_sum = OpIAdd %u32 " + pointer + "_bhi " + pointer + "_ohi\n";
            text += pointer + "_hi = OpIAdd %u32 " + pointer + "_sum " + pointer + "_carry\n";
            text += pointer + "_pair = OpCompositeConstruct %v2u32 " + pointer + "_lo " + pointer + "_hi\n";
            text += pointer + " = OpBitcast %pa_v2u32 " + pointer + "_pair\n";
            return text;
        };
        const std::string aligned = spec.addressed ? " Aligned 8" : "";

        std::string o;
        o += "%lid_var = OpVariable %ptr_in_v3u32 Input\n";
        o += "%wgid_var = OpVariable %ptr_in_v3u32 Input\n";
        for (uint32_t member = 0; member < 5; ++member) {
            o += "%sr_m" + std::to_string(member) + " = OpConstant %u32 " + std::to_string(member) + "\n";
        }
        o += "%sr_three = OpConstant %u32 3\n";
        o += "%sr_high = OpConstant %u32 29\n";
        o += "%sr_local = OpConstant %u32 " + ls + "\n";
        o += "%sr_two = OpConstant %u32 2\n";
        o += "%sr_sem = OpConstant %u32 264\n";
        o += "%sr_abs = OpConstant %u32 2147483647\n";
        o += "%sr_id_lo = OpConstant %u32 0\n";
        o += "%sr_id_hi = OpConstant %u32 " + std::to_string(identity_hi) + "\n";
        o += "%sr_identity = OpConstantComposite %v2u32 %sr_id_lo %sr_id_hi\n";
        o += "%sr_arr_t = OpTypeArray %v2u32 %sr_local\n";
        o += "%sr_p_arr = OpTypePointer Workgroup %sr_arr_t\n";
        o += "%sr_shared = OpVariable %sr_p_arr Workgroup\n";
        o += "%sr_p_sh = OpTypePointer Workgroup %v2u32\n";
        o += "%sr_pf_v2 = OpTypePointer Function %v2u32\n";
        o += "%sr_pf_u32 = OpTypePointer Function %u32\n";
        o += soft.declarations;
        o += "\n";
        o += soft.functions;

        o += "%main = OpFunction %void None %voidfn\n";
        o += "%entry = OpLabel\n";
        o += "%sr_acc = OpVariable %sr_pf_v2 Function\n";
        o += "%sr_k = OpVariable %sr_pf_u32 Function\n";
        o += "%sr_lid3 = OpLoad %v3u32 %lid_var\n";
        o += "%sr_lid = OpCompositeExtract %u32 %sr_lid3 0\n";
        o += "%sr_wg3 = OpLoad %v3u32 %wgid_var\n";
        o += "%sr_seg = OpCompositeExtract %u32 %sr_wg3 0\n";
        o += "%sr_len_p = OpAccessChain %ppc_u32 %pc " + push_member(0) + "\n";
        o += "%sr_len = OpLoad %u32 %sr_len_p\n";
        o += "%sr_stride_p = OpAccessChain %ppc_u32 %pc " + push_member(1) + "\n";
        o += "%sr_stride_pc = OpLoad %u32 %sr_stride_p\n";
        o += "%sr_off_p = OpAccessChain %ppc_u32 %pc " + push_member(2) + "\n";
        o += "%sr_off = OpLoad %u32 %sr_off_p\n";
        o += "%sr_seg_off = OpIMul %u32 %sr_seg %sr_stride_pc\n";
        o += "%sr_base = OpIAdd %u32 %sr_seg_off %sr_off\n";
        o += "OpStore %sr_acc %sr_identity\n";
        o += "OpStore %sr_k %sr_lid\n";
        o += "OpBranch %sr_hdr\n\n";

        o += "%sr_hdr = OpLabel\n";
        o += "OpLoopMerge %sr_merge %sr_cont None\n";
        o += "OpBranch %sr_cond\n\n";

        o += "%sr_cond = OpLabel\n";
        o += "%sr_kv = OpLoad %u32 %sr_k\n";
        o += "%sr_inside = OpULessThan %bool %sr_kv %sr_len\n";
        o += "OpBranchConditional %sr_inside %sr_body %sr_merge\n\n";

        o += "%sr_body = OpLabel\n";
        o += "%sr_idx = OpIAdd %u32 %sr_base %sr_kv\n";
        o += element(in, 0, "%sr_idx", "gep");
        o += "%sr_x0 = OpLoad %v2u32 %sr_gep" + aligned + "\n";
        switch (spec.map) {
        case ReductionMap::Abs:
            o += "%sr_x0lo = OpCompositeExtract %u32 %sr_x0 0\n";
            o += "%sr_x0hi = OpCompositeExtract %u32 %sr_x0 1\n";
            o += "%sr_x0ha = OpBitwiseAnd %u32 %sr_x0hi %sr_abs\n";
            o += "%sr_x = OpCompositeConstruct %v2u32 %sr_x0lo %sr_x0ha\n";
            break;
        case ReductionMap::Square:
            o += "%sr_x = OpFunctionCall %v2u32 " + std::string(soft_double_mul) + " %sr_x0 %sr_x0\n";
            break;
        case ReductionMap::Identity:
        default:
            o += "%sr_x = OpCopyObject %v2u32 %sr_x0\n";
            break;
        }
        o += "%sr_a = OpLoad %v2u32 %sr_acc\n";
        o += emit_segmented_combine(spec.op, "acc", "%sr_a", "%sr_x");
        o += "OpStore %sr_acc %sr_acc_res\n";
        o += "OpBranch %sr_cont\n\n";

        o += "%sr_cont = OpLabel\n";
        o += "%sr_kv2 = OpLoad %u32 %sr_k\n";
        o += "%sr_kn = OpIAdd %u32 %sr_kv2 %sr_local\n";
        o += "OpStore %sr_k %sr_kn\n";
        o += "OpBranch %sr_hdr\n\n";

        o += "%sr_merge = OpLabel\n";
        o += "%sr_final = OpLoad %v2u32 %sr_acc\n";
        o += "%sr_own = OpAccessChain %sr_p_sh %sr_shared %sr_lid\n";
        o += "OpStore %sr_own %sr_final\n";
        o += "OpControlBarrier %sr_two %sr_two %sr_sem\n";
        o += "%sr_s_init = OpShiftRightLogical %u32 %sr_local %c1u\n";
        o += "OpBranch %sr_t_hdr\n\n";

        o += "%sr_t_hdr = OpLabel\n";
        o += "%sr_stride = OpPhi %u32 %sr_s_init %sr_merge %sr_s_next %sr_t_cont\n";
        o += "OpLoopMerge %sr_t_merge %sr_t_cont None\n";
        o += "OpBranch %sr_t_body\n\n";

        o += "%sr_t_body = OpLabel\n";
        o += "%sr_active = OpULessThan %bool %sr_lid %sr_stride\n";
        o += "OpSelectionMerge %sr_sel_merge None\n";
        o += "OpBranchConditional %sr_active %sr_do %sr_sel_merge\n\n";

        o += "%sr_do = OpLabel\n";
        o += "%sr_pa = OpAccessChain %sr_p_sh %sr_shared %sr_lid\n";
        o += "%sr_va = OpLoad %v2u32 %sr_pa\n";
        o += "%sr_lb = OpIAdd %u32 %sr_lid %sr_stride\n";
        o += "%sr_pb = OpAccessChain %sr_p_sh %sr_shared %sr_lb\n";
        o += "%sr_vb = OpLoad %v2u32 %sr_pb\n";
        o += emit_segmented_combine(spec.op, "tree", "%sr_va", "%sr_vb");
        o += "OpStore %sr_pa %sr_tree_res\n";
        o += "OpBranch %sr_sel_merge\n\n";

        o += "%sr_sel_merge = OpLabel\n";
        o += "OpBranch %sr_t_cont\n\n";

        o += "%sr_t_cont = OpLabel\n";
        o += "OpControlBarrier %sr_two %sr_two %sr_sem\n";
        o += "%sr_s_next = OpShiftRightLogical %u32 %sr_stride %c1u\n";
        o += "%sr_done = OpIEqual %bool %sr_s_next %c0u\n";
        o += "OpBranchConditional %sr_done %sr_t_merge %sr_t_hdr\n\n";

        o += "%sr_t_merge = OpLabel\n";
        o += "%sr_first = OpIEqual %bool %sr_lid %c0u\n";
        o += "OpSelectionMerge %sr_w_merge None\n";
        o += "OpBranchConditional %sr_first %sr_w_do %sr_w_merge\n\n";

        o += "%sr_w_do = OpLabel\n";
        o += "%sr_rp = OpAccessChain %sr_p_sh %sr_shared %c0u\n";
        o += "%sr_result = OpLoad %v2u32 %sr_rp\n";
        o += element(out, 1, "%sr_seg", "op");
        o += "OpStore %sr_op %sr_result" + aligned + "\n";
        o += "OpBranch %sr_w_merge\n\n";

        o += "%sr_w_merge = OpLabel\n";
        o += "OpReturn\n";
        o += "OpFunctionEnd\n";
        return o;
    }

} // namespace

namespace {
    bool is_double_format(Kakshya::GpuDataFormat fmt) noexcept
    {
        switch (fmt) {
        case Kakshya::GpuDataFormat::FLOAT64:
        case Kakshya::GpuDataFormat::VEC2_F64:
        case Kakshya::GpuDataFormat::VEC3_F64:
        case Kakshya::GpuDataFormat::VEC4_F64:
            return true;
        default:
            return false;
        }
    }
}

std::string double_field_reason(const ShaderSpec& spec)
{
    for (const auto& b : spec.bindings) {
        if (is_double_format(b.format)) {
            return "binding '" + b.name + "' uses a 64-bit float format";
        }
    }
    for (const auto& f : spec.pc_fields) {
        if (is_double_format(f.format)) {
            return "push constant field '" + f.name + "' uses a 64-bit float format";
        }
    }
    return {};
}

std::string emit_spirv_asm(const ShaderSpec& spec)
{
    if (spec.addressed && spec.tmpl != KernelTemplate::WordPairMap
        && spec.tmpl != KernelTemplate::FFT && spec.tmpl != KernelTemplate::OverlapAdd
        && spec.tmpl != KernelTemplate::SegmentedReduction && spec.tmpl != KernelTemplate::LaggedPair
        && spec.tmpl != KernelTemplate::SegmentedArgMax && spec.tmpl != KernelTemplate::ComplexMultiplyAccumulate
        && spec.tmpl != KernelTemplate::StockhamPass && !is_strided(spec)) {
        return {};
    }
    if (!is_strided(spec) && is_strided_op(spec.op)) {
        return {};
    }

    if (is_strided(spec)) {
        const auto [decorations, body] = emit_strided(spec);
        return body.empty() ? std::string {} : emit_header(spec) + emit_decorations(spec) + decorations + emit_types(spec) + body;
    }

    std::string src;
    src += emit_header(spec);
    src += emit_decorations(spec);
    src += emit_types(spec);

    if (spec.tmpl == KernelTemplate::Convolve2D) {
        src += emit_convolve2d_body(spec);
        return src;
    }

    bool has_image = false;
    for (const auto& b : spec.bindings) {
        if (b.modality == Kakshya::DataModality::IMAGE_2D) {
            has_image = true;
            break;
        }
    }

    if (has_image) {
        src += emit_image_body(spec);
        return src;
    }

    switch (spec.tmpl) {
    case KernelTemplate::Reduction:
        src += (spec.op == KernelOp::MaxIndex) ? emit_max_index_body(spec) : emit_reduction_body(spec);
        break;
    case KernelTemplate::Scan:
        src += emit_scan_body(spec);
        break;
    case KernelTemplate::SegmentedReduction:
        src += emit_segmented_reduction(spec);
        break;
    case KernelTemplate::FFT:
        src += emit_fft(spec);
        break;
    case KernelTemplate::LaggedPair:
        src += emit_lagged_pair(spec);
        break;
    case KernelTemplate::WordPairMap:
        src += emit_word_pair_map(spec);
        break;
    case KernelTemplate::OverlapAdd:
        src += emit_overlap_add(spec);
        break;
    case KernelTemplate::StockhamPass:
        src += emit_stockham_pass(spec);
        break;
    case KernelTemplate::ComplexMultiplyAccumulate:
        src += emit_complex_multiply_accumulate(spec);
        break;
    case KernelTemplate::SegmentedArgMax:
        src += emit_segmented_argmax(spec);
        break;
    case KernelTemplate::Skin:
        src += emit_skin(spec);
        break;
    case KernelTemplate::WeightedRecords:
        src += emit_weighted_records(spec);
        break;
    case KernelTemplate::CornerNormals:
        src += emit_corner_normals(spec);
        break;
    case KernelTemplate::DisplacedRecords:
        src += emit_displaced_records(spec);
        break;
    case KernelTemplate::BitonicSort:
        src += emit_bitonic_body(spec);
        break;
    case KernelTemplate::Stencil:
        src += emit_stencil_body(spec);
        break;
    case KernelTemplate::Elementwise:
    case KernelTemplate::GeometryEmit:
    default:
        src += emit_elementwise_body(spec);
        break;
    }
    return src;
}

std::string emit_glsl_kernel(const ShaderSpec& spec)
{
    const auto& ws = spec.workgroup_size;
    const auto& ks = *spec.kernel;

    bool has_image = false;
    for (const auto& b : spec.bindings) {
        if (b.modality == Kakshya::DataModality::IMAGE_2D)
            has_image = true;
    }

    std::string o;
    o += "#version 460\n";
    if (spec.addressed)
        o += "#extension GL_EXT_buffer_reference : require\n";
    o += "layout(local_size_x = " + std::to_string(ws[0])
        + ", local_size_y = " + std::to_string(ws[1])
        + ", local_size_z = " + std::to_string(ws[2]) + ") in;\n\n";

    std::vector<std::string_view> declared;
    for (const auto& b : spec.bindings) {
        if (!b.record || std::ranges::contains(declared, b.record->name))
            continue;
        declared.push_back(b.record->name);
        o += "struct " + std::string(b.record->name) + " {\n";
        for (const auto& field : b.record->fields) {
            o += "    " + std::string(glsl_type(field.format)) + " " + std::string(field.name)
                + (field.count > 0 ? "[" + std::to_string(field.count) + "]" : "") + ";\n";
        }
        o += "};\n";
    }

    for (const auto& b : spec.bindings) {
        if (b.modality == Kakshya::DataModality::IMAGE_2D) {
            const std::string qual = (b.direction == BindingDirection::Input)
                ? "readonly"
                : "writeonly";
            o += "layout(set = 0, binding = " + std::to_string(b.binding_index)
                + ", rgba32f) " + qual + " uniform image2D " + b.name + ";\n";
            continue;
        }
        if (b.modality == Kakshya::DataModality::TEXTURE_2D) {
            o += "layout(set = 0, binding = " + std::to_string(b.binding_index)
                + ") uniform sampler2D " + b.name + ";\n";
            continue;
        }
        const auto t = b.record ? std::string(b.record->name) : std::string(glsl_type(b.format));
        if (spec.addressed) {
            o += "layout(buffer_reference, std430, buffer_reference_align = " + std::to_string(b.record ? b.record->alignment : Kakshya::gpu_data_format_align(b.format))
                + ") buffer Block_" + b.name + " { " + t + " elements_[]; };\n";
            continue;
        }
        o += "layout(set = 0, binding = " + std::to_string(b.binding_index)
            + ", std430) buffer Block_" + b.name
            + " { " + t + " " + b.name + "[]; };\n";
    }

    if (!spec.pc_fields.empty() || spec.addressed) {
        o += "\nlayout(push_constant) uniform PC {\n";
        if (spec.addressed) {
            for (const auto& b : spec.bindings)
                o += "    Block_" + b.name + " addr_" + b.name + ";\n";
        }
        for (const auto& f : spec.pc_fields)
            o += "    " + std::string(glsl_type(f.format)) + " " + f.name + ";\n";
        o += "} pc;\n";
    }

    if (spec.addressed) {
        for (const auto& b : spec.bindings)
            o += "#define " + b.name + " pc.addr_" + b.name + ".elements_\n";
    }

    if (!spec.glsl_preamble.empty()) {
        o += "\n" + spec.glsl_preamble + "\n";
    }

    for (const auto& f : spec.functions) {
        o += "\n" + f.return_type + " " + f.name + "(" + f.params + ") {\n";
        o += f.body;
        o += "\n}\n";
    }

    o += "\nvoid main() {\n";
    o += spec.addressed
        ? "    uint i = gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * gl_NumWorkGroups.x * gl_WorkGroupSize.x;\n"
        : "    uint i = gl_GlobalInvocationID.x;\n";
    if (has_image)
        o += "    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);\n";

    for (const auto& f : spec.pc_fields) {
        const auto t = std::string(glsl_type(f.format));
        o += "    " + t + " " + f.name + " = pc." + f.name + ";\n";
    }

    o += ks.body;
    o += "\n}\n";
    return o;
}

} // namespace MayaFlux::Portal::Graphics::detail
