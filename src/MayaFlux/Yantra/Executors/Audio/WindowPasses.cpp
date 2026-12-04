#include "WindowPasses.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"

#include "FftContext.hpp"
#include "LaggedPair.hpp"
#include "SegmentedReductionContext.hpp"
#include "WordPairMap.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Portal::Graphics::KernelOp;
    using Portal::Graphics::PairMap;
    using Portal::Graphics::ReductionMap;
    using Portal::Graphics::SpectrumOutput;

    constexpr auto k_word = GpuBufferBinding::ElementType::VEC2_U32;
    constexpr size_t k_chunk_samples = size_t { 1 } << 20;
    constexpr size_t k_chunk_windows = 4096;
    constexpr uint32_t k_workgroup = 256;

    enum Buffer : uint32_t {
        Values,
        Twiddle,
        Taper,
        Weights,
        Result,
        Spectrum,
        Power,
        Magnitude
    };

    size_t window_count(size_t samples, uint32_t window, uint32_t hop)
    {
        if (window == 0 || hop == 0) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "WindowPasses: the window and hop must be at least 1");
        }
        return samples < window ? 0 : (samples - window) / hop + 1;
    }

}

struct WindowPasses::Contexts {
    std::map<std::pair<KernelOp, ReductionMap>, GpuComputeConfig> reductions;
    std::optional<GpuComputeConfig> crossings;
    std::map<uint32_t, GpuComputeConfig> transforms;
    std::map<uint32_t, GpuComputeConfig> spectra;
    std::optional<GpuComputeConfig> pair_power;
    std::optional<GpuComputeConfig> root;
    std::optional<GpuComputeConfig> rise;
    std::shared_ptr<GpuDispatchRecorder> recording;
    std::unique_ptr<WordPairExecutionContext> context;

    /** The context takes its first pipeline's config; every stage names its own. */
    void ensure_context(const GpuComputeConfig& config)
    {
        if (context) {
            return;
        }
        recording = std::make_shared<GpuDispatchRecorder>(true);
        auto made = std::make_unique<WordPairExecutionContext>(
            config, std::vector<GpuBufferBinding> {}, false, "WindowPasses", recording->compute_isolated());
        made->set_recording(recording);
        if (!made->ensure_gpu_ready()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "WindowPasses needs a graphics device and none is available");
        }
        context = std::move(made);
    }

    [[nodiscard]] uint64_t address(Buffer buffer) const
    {
        return context->shared_buffer_address(0, buffer);
    }

    void ensure(Buffer buffer, size_t count)
    {
        context->ensure_shared_buffer(0, buffer, count, k_word);
    }

    void upload(Buffer buffer, std::span<const double> values)
    {
        ensure(buffer, values.size());
        const auto words = OperationHelper::encode_word_pairs(values, 0, false, false);
        context->upload_shared_raw(0, buffer, words.data(), words.size());
    }

    /**
     * Run every window in chunks. stage_of(chunk, geometry) uploads what the chunk needs and gives the stage
     * that leaves one value per window of geometry in Result. width is the words a sample takes.
     */
    template <typename StageOf>
    std::vector<double> chunks(std::span<const double> signal, uint32_t window, uint32_t hop, size_t windows,
        StageOf stage_of)
    {
        std::vector<double> out;
        out.reserve(windows);
        const size_t per_chunk = std::clamp<size_t>(k_chunk_samples / hop, 1, k_chunk_windows);
        for (size_t first = 0; first < windows; first += per_chunk) {
            const size_t count = std::min(per_chunk, windows - first);
            const auto chunk = signal.subspan(first * hop, (count - 1) * hop + window);
            const SegmentGeometry geometry { .length = window, .stride = hop, .offset = 0, .count = static_cast<uint32_t>(count) };

            ensure(Result, count);
            context->record_stages({ stage_of(chunk, geometry) });
            const auto values = context->download_words(Result, count);
            out.insert(out.end(), values.begin(), values.end());
        }
        return out;
    }
};

WindowPasses::WindowPasses() = default;
WindowPasses::~WindowPasses() = default;

WindowPasses::Contexts& WindowPasses::contexts()
{
    if (!m_contexts) {
        m_contexts = std::make_unique<Contexts>();
    }
    return *m_contexts;
}

std::vector<double> WindowPasses::reduce(std::span<const double> signal, uint32_t window, uint32_t hop,
    KernelOp combine, ReductionMap map)
{
    const size_t windows = window_count(signal.size(), window, hop);
    if (windows == 0) {
        return {};
    }
    auto& c = contexts();
    auto found = c.reductions.find({ combine, map });
    if (found == c.reductions.end()) {
        found = c.reductions.emplace(std::pair { combine, map },
                                config_from_spec(SegmentedReductionContext::reduction_spec(combine, map, k_workgroup, true)))
                    .first;
    }
    const GpuComputeConfig& config = found->second;
    c.ensure_context(config);

    return c.chunks(signal, window, hop, windows, [&](std::span<const double> chunk, const SegmentGeometry& geometry) {
        c.upload(Values, chunk);
        return segmented_reduction_stage(config, geometry, c.address(Values), c.address(Result));
    });
}

std::vector<double> WindowPasses::sign_changes(std::span<const double> signal, uint32_t window, uint32_t hop)
{
    const size_t windows = window_count(signal.size(), window, hop);
    if (windows == 0) {
        return {};
    }
    auto& c = contexts();
    if (!c.crossings) {
        c.crossings = config_from_spec(lagged_pair_spec(PairMap::SignChange, false, k_workgroup, true));
    }
    c.ensure_context(*c.crossings);

    return c.chunks(signal, window, hop, windows, [&](std::span<const double> chunk, const SegmentGeometry& geometry) {
        c.upload(Values, chunk);
        return lagged_pair_stage(*c.crossings, geometry, 1, 1, c.address(Values), c.address(Result));
    });
}

std::vector<double> WindowPasses::power_sums(std::span<const double> signal, uint32_t window, uint32_t hop,
    std::span<const double> weights)
{
    const size_t windows = window_count(signal.size(), window, hop);
    if (window < 2 || window > max_points || !std::has_single_bit(window)
        || weights.size() != static_cast<size_t>(window) / 2 + 1) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(),
            "WindowPasses: a window of {} with {} weights cannot be transformed", window, weights.size());
    }
    if (windows == 0) {
        return {};
    }
    auto& c = contexts();
    auto found = c.transforms.find(window);
    if (found == c.transforms.end()) {
        found = c.transforms.emplace(window,
                                config_from_spec(FftContext::fft_spec(window, SpectrumOutput::Projection, 1, true)))
                    .first;
    }
    const GpuComputeConfig& config = found->second;
    c.ensure_context(config);

    c.upload(Twiddle, FftContext::twiddles(window, false));
    c.upload(Taper, Kinesis::Discrete::hann(window));
    c.upload(Weights, weights);

    return c.chunks(signal, window, hop, windows, [&](std::span<const double> chunk, const SegmentGeometry& geometry) {
        std::vector<double> interleaved(chunk.size() * 2, 0.0);
        for (size_t i = 0; i < chunk.size(); ++i) {
            interleaved[2 * i] = chunk[i];
        }
        c.upload(Values, interleaved);
        return fft_stage(config, geometry, 1.0, c.address(Values), c.address(Twiddle), c.address(Taper),
            c.address(Result), c.address(Weights));
    });
}

std::vector<double> WindowPasses::spectral_flux(std::span<const double> signal, uint32_t window, uint32_t hop)
{
    using Portal::Graphics::WordPairOp;

    const size_t windows = window_count(signal.size(), window, hop);
    if (window < 2 || window > max_points || !std::has_single_bit(window)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "WindowPasses: a window of {} cannot be transformed", window);
    }
    if (windows < 2) {
        return {};
    }
    auto& c = contexts();
    auto found = c.spectra.find(window);
    if (found == c.spectra.end()) {
        found = c.spectra.emplace(window,
                             config_from_spec(FftContext::fft_spec(window, SpectrumOutput::Complex, 0, true)))
                    .first;
    }
    const GpuComputeConfig& transform = found->second;
    if (!c.rise) {
        c.pair_power = config_from_spec(word_pair_map_spec(WordPairOp::PairPower, k_workgroup, true));
        c.root = config_from_spec(word_pair_map_spec(WordPairOp::Sqrt, k_workgroup, true));
        c.rise = config_from_spec(lagged_pair_spec(PairMap::RectifiedDifference, false, k_workgroup, true));
    }
    c.ensure_context(transform);

    c.upload(Twiddle, FftContext::twiddles(window, false));
    c.upload(Taper, Kinesis::Discrete::hann(window));

    const uint32_t width = window * 2;
    const size_t per_chunk = std::max<size_t>(2,
        std::min({ k_chunk_samples / hop, k_chunk_windows, k_chunk_samples / width }));

    std::vector<double> out;
    out.reserve(windows - 1);
    for (size_t first = 0; first + 1 < windows; first += per_chunk - 1) {
        const size_t count = std::min(per_chunk, windows - first);
        const auto chunk = signal.subspan(first * hop, (count - 1) * hop + window);
        std::vector<double> interleaved(chunk.size() * 2, 0.0);
        for (size_t i = 0; i < chunk.size(); ++i) {
            interleaved[2 * i] = chunk[i];
        }

        const size_t words = count * width;
        c.upload(Values, interleaved);
        c.ensure(Spectrum, words);
        c.ensure(Power, words);
        c.ensure(Magnitude, words);
        c.ensure(Result, count - 1);

        const SegmentGeometry frames { .length = window, .stride = hop, .offset = 0, .count = static_cast<uint32_t>(count) };
        const SegmentGeometry pairs {
            .length = width * 2, .stride = width, .offset = 0, .count = static_cast<uint32_t>(count - 1)
        };
        c.context->record_stages({
            fft_stage(transform, frames, 1.0, c.address(Values), c.address(Twiddle), c.address(Taper), c.address(Spectrum)),
            word_pair_map_stage(*c.pair_power, WordPairOp::PairPower, words,
                c.address(Spectrum), 0, c.address(Power), 1, 0, k_workgroup),
            word_pair_map_stage(*c.root, WordPairOp::Sqrt, words,
                c.address(Power), 0, c.address(Magnitude), 1, 0, k_workgroup),
            lagged_pair_stage(*c.rise, pairs, width, 1, c.address(Magnitude), c.address(Result)),
        });

        for (const double value : c.context->download_words(Result, count - 1)) {
            out.push_back(value / 2.0);
        }
    }
    return out;
}

} // namespace MayaFlux::Yantra
