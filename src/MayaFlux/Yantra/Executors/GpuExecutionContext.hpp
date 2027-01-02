#pragma once

#include "GpuDispatchCore.hpp"

namespace MayaFlux::Yantra {

/**
 * @class GpuExecutionContext
 * @brief Type-parameterised shell over GpuDispatchCore.
 *
 * Handles the two type-aware boundary steps:
 *   1. Extracting input data for dispatch_core  — overridable via extract_inputs().
 *   2. Reconstructing a Datum<OutputType>       — overridable via collect_gpu_outputs().
 *
 * All resource management, buffer staging, dispatch orchestration, and
 * virtual override points live in GpuDispatchCore and are compiled once
 * in GpuDispatchCore.cpp.
 *
 * Subclasses override GpuDispatchCore virtuals (declare_buffer_bindings,
 * on_before_gpu_dispatch, prepare_gpu_inputs, calculate_dispatch_size)
 * directly;
 * Subclasses that do not operate on numeric channels (e.g. image-only shaders)
 * override extract_inputs() to return empty channels and override
 * collect_gpu_outputs() to pull from get_output_image() instead of the float
 * readback.
 *
 * @tparam InputType  ComputeData type accepted.
 * @tparam OutputType ComputeData type produced.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>,
    ComputeData OutputType = InputType>
class GpuExecutionContext : public GpuDispatchCore {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;

    explicit GpuExecutionContext(GpuComputeConfig config, bool compute_isolated = true)
        : GpuDispatchCore(std::move(config), compute_isolated)
    {
    }

    ~GpuExecutionContext() override = default;

    GpuExecutionContext(const GpuExecutionContext&) = delete;
    GpuExecutionContext& operator=(const GpuExecutionContext&) = delete;
    GpuExecutionContext(GpuExecutionContext&&) = delete;
    GpuExecutionContext& operator=(GpuExecutionContext&&) = delete;

    /**
     * @brief Dispatch to GPU and reconstruct a typed output Datum.
     *
     * Routes to dispatch_core_chained for CHAINED mode; all other modes
     * use dispatch_core.  Both paths are defined in GpuDispatchCore.cpp.
     *
     * @param input Input Datum to process.
     * @param ctx ExecutionContext; CHAINED mode requires ChainedParams, CHAINED_INDIRECT requires
     *            ChainedIndirectParams in parameters.
     * @throws std::runtime_error If GPU initialisation fails.
     */
    virtual output_type execute(const input_type& input, const ExecutionContext& ctx)
    {
        if (!ensure_gpu_ready()) {
            error<std::runtime_error>(
                Journal::Component::Yantra,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "GpuExecutionContext: GPU initialisation failed");
        }

        auto [ch_copies, structure_info] = extract_inputs(input);

        GpuChannelResult raw;
        switch (ctx.mode) {
        case ExecutionMode::CHAINED:
            raw = dispatch_core_chained(ch_copies, structure_info, ctx);
            break;
        case ExecutionMode::CHAINED_INDIRECT:
            raw = dispatch_core_chained_indirect(ch_copies, structure_info, ctx);
            break;
        default:
            raw = dispatch_core(ch_copies, structure_info);
            break;
        }

        return collect_gpu_outputs(raw, ch_copies, structure_info);
    }

protected:
    /**
     * @brief Extract channel data and structure metadata from the input Datum.
     *
     * - A tensor, where every buffer the shader reads is float32: copied as float32, and
     *   not through double. Returns ({}, structure_info).
     * - float / uint32_t: copies raw bytes natively via
     *   flatten_native_variants_to_staging, uploaded unchanged to the binding
     *   of the same element type. Returns ({}, structure_info).
     * - uint8_t / uint16_t / double / complex / anything else: converts spans to
     *   vector<vector<double>> for the standard double staging path, where each
     *   integer value is cast to double and then to float. Pixel data belongs in
     *   an image binding, not here.
     *
     * Override to return ({}, {}) when channel extraction is not needed
     * (e.g. image-only shaders that stage via on_before_gpu_dispatch).
     */
    virtual std::pair<std::vector<std::vector<double>>, DataStructureInfo>
    extract_inputs(const input_type& input)
    {
        m_staged_lengths.clear();
        if constexpr (TensorContainerData<InputType>) {
            if (input.data && inputs_accept(Kakshya::GpuDataFormat::FLOAT32) && !Kakshya::is_structured_modality(input.modality)) {
                auto [floats, info] = OperationHelper::extract_structured_float(const_cast<input_type&>(input));
                flatten_native_variants_to_staging(std::vector<Kakshya::DataSpanVariant>(floats.begin(), floats.end()), info);
                std::ranges::transform(floats, std::back_inserter(m_staged_lengths), [](const auto& channel) { return channel.size(); });
                return { {}, std::move(info) };
            }
        }

        auto info = OperationHelper::get_structure_info(const_cast<input_type&>(input));

        const std::type_index native_type = [&]() -> std::type_index {
            if constexpr (std::is_same_v<
                              std::decay_t<decltype(input.data)>,
                              std::shared_ptr<Kakshya::SignalSourceContainer>>) {
                if (input.data)
                    return input.data->value_element_type();
            } else if constexpr (std::is_same_v<
                                     std::decay_t<decltype(input.data)>,
                                     std::vector<Kakshya::DataVariant>>) {
                if (!input.data.empty())
                    return Kakshya::FrameView(OperationHelper::extract_native_data(input.data[0])).element_type();
            }
            return typeid(double);
        }();

        const bool is_native_non_double = native_type == typeid(float) || native_type == typeid(uint32_t);

        if (is_native_non_double) {
            if constexpr (std::is_same_v<
                              std::decay_t<decltype(input.data)>,
                              std::vector<Kakshya::DataVariant>>) {
                flatten_native_variants_to_staging(input.data, info);
            } else if constexpr (std::is_same_v<
                                     std::decay_t<decltype(input.data)>,
                                     std::shared_ptr<Kakshya::SignalSourceContainer>>) {
                flatten_native_variants_to_staging(OperationHelper::container_variants(input.data, input.needs_processig()), info);
            }
            return { {}, std::move(info) };
        }

        auto [spans, double_info] = OperationHelper::extract_structured_double(
            const_cast<input_type&>(input));

        std::vector<std::vector<double>> channels(spans.size());
        for (size_t c = 0; c < spans.size(); ++c)
            channels[c].assign(spans[c].begin(), spans[c].end());
        return { std::move(channels), std::move(double_info) };
    }

    /**
     * @brief Reconstruct Datum<OutputType> from a GpuChannelResult.
     *
     * Branches on structure_info.original_type:
     *
     * - Non-double native types (float, uint8_t, uint16_t, uint32_t):
     *   reads raw bytes directly from the first OUTPUT binding via download_binding
     *   rather than the float readback path, then packs them into a DataVariant
     *   in the correct native type. No float reinterpretation of pixel bytes.
     *
     * - Double / complex / other: reads raw.primary as float, widens to double
     *   per channel, delegates to reconstruct_from_double. Unchanged from
     *   previous behaviour.
     *
     * Override to perform custom readback interpretation (e.g. image containers).
     */
    virtual output_type collect_gpu_outputs(
        const GpuChannelResult& raw,
        const std::vector<std::vector<double>>& channels,
        const DataStructureInfo& structure_info)
    {
        output_type result;

        const auto& ot = structure_info.original_type;
        const bool is_native_non_double = ot == std::type_index(typeid(std::vector<float>)) || ot == std::type_index(typeid(std::vector<uint8_t>)) || ot == std::type_index(typeid(std::vector<uint16_t>)) || ot == std::type_index(typeid(std::vector<uint32_t>));

        if (is_native_non_double) {
            const size_t out_idx = find_first_output_index();
            const size_t allocated = m_resources.buffer_allocated_bytes(dispatch_key(), out_idx);
            if (allocated > 0) {
                std::vector<uint8_t> raw_bytes(allocated);
                download_binding(out_idx, raw_bytes.data(), allocated);

                auto native_variant = OperationHelper::reconstruct_from_double<Kakshya::DataVariant>(
                    { std::vector<double>(allocated / sizeof(double), 0.0) },
                    structure_info);
                std::visit([&](auto& vec) {
                    using V = typename std::decay_t<decltype(vec)>::value_type;
                    vec.resize(allocated / sizeof(V));
                    std::memcpy(vec.data(), raw_bytes.data(), allocated);
                },
                    native_variant);

                if constexpr (std::is_same_v<OutputType, std::vector<Kakshya::DataVariant>>) {
                    result.data = { std::move(native_variant) };
                } else if constexpr (std::is_same_v<OutputType, Kakshya::DataVariant>) {
                    result.data = std::move(native_variant);
                }
            }
            for (const auto& [idx, bytes] : raw.aux)
                result.metadata["gpu_output_" + std::to_string(idx)] = bytes;
            return result;
        }

        std::vector<size_t> lengths = m_staged_lengths;
        if (!channels.empty()) {
            lengths.clear();
            std::ranges::transform(channels, std::back_inserter(lengths), [](const auto& ch) { return ch.size(); });
        }
        const size_t total = std::accumulate(lengths.begin(), lengths.end(), size_t { 0 });
        if (!raw.primary.empty() && !lengths.empty() && raw.primary.size() >= total) {
            auto from = raw.primary.begin();
            std::vector<std::vector<double>> result_ch;
            result_ch.reserve(lengths.size());
            for (const size_t length : lengths) {
                result_ch.emplace_back(from, from + static_cast<std::ptrdiff_t>(length));
                from += static_cast<std::ptrdiff_t>(length);
            }
            result = Datum<OutputType>(
                OperationHelper::reconstruct_from_double<OutputType>(result_ch, structure_info));
        }
        for (const auto& [idx, bytes] : raw.aux)
            result.metadata["gpu_output_" + std::to_string(idx)] = bytes;
        return result;
    }

private:
    /** Lengths of the channels staged from a tensor, which is what the result is split into again. */
    std::vector<size_t> m_staged_lengths;
};

} // namespace MayaFlux::Yantra
