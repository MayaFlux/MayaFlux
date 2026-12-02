#include "SeriesSource.hpp"

#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Buffers/VKBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma::Plot {

namespace detail {

    bool series_is_double(Kakshya::GpuDataFormat format) noexcept
    {
        return format == Kakshya::GpuDataFormat::FLOAT64 || format == Kakshya::GpuDataFormat::VEC2_U32;
    }

    void require_series_format(Kakshya::GpuDataFormat format, const char* who)
    {
        if (format != Kakshya::GpuDataFormat::FLOAT32 && !series_is_double(format)) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(),
                "{}: element format {} is not drawable, use FLOAT32, FLOAT64 or VEC2_U32",
                who, static_cast<int>(format));
        }
    }

} // namespace detail

// =============================================================================
// SeriesSource, SeriesStorage
// =============================================================================

SeriesSource SeriesSource::of(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    if (!buffer) {
        return {};
    }
    return SeriesSource { .address = buffer->get_device_address(), .hold = buffer };
}

struct SeriesStorage::State {
    Buffers::VKBufferResources::GenerationSlot slot;
    uint64_t address { 0 };
    size_t elements { 0 };
    Kakshya::GpuDataFormat format { Kakshya::GpuDataFormat::FLOAT32 };

    State() = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;
    State(State&&) = delete;
    State& operator=(State&&) = delete;
    ~State() { Buffers::retire_slot(slot); }
};

SeriesStorage::SeriesStorage(size_t elements, Kakshya::GpuDataFormat format)
    : m_state(std::make_shared<State>())
{
    if (elements == 0) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "SeriesStorage: capacity must be at least one element");
    }
    detail::require_series_format(format, "SeriesStorage");
    const size_t width = Kakshya::gpu_data_format_bytes(format);
    const std::vector<uint8_t> zeros(elements * width, 0);
    m_state->address = Buffers::allocate_address_slot(m_state->slot, zeros.data(), zeros.size());
    if (m_state->address == 0) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::BufferManagement,
            std::source_location::current(), "SeriesStorage: {} elements could not be allocated", elements);
    }
    m_state->elements = elements;
    m_state->format = format;
}

SeriesStorage::~SeriesStorage() = default;

size_t SeriesStorage::write(std::span<const double> values, size_t first)
{
    if (first >= m_state->elements) {
        return 0;
    }
    const size_t n = std::min(values.size(), m_state->elements - first);
    auto* base = static_cast<uint8_t*>(m_state->slot.mapped_ptr);
    if (detail::series_is_double(m_state->format)) {
        std::memcpy(base + first * sizeof(double), values.data(), n * sizeof(double));
    } else {
        auto* out = reinterpret_cast<float*>(base) + first;
        for (size_t i = 0; i < n; ++i) {
            out[i] = static_cast<float>(values[i]);
        }
    }
    return n;
}

size_t SeriesStorage::size() const noexcept
{
    return m_state->elements;
}

SeriesSource SeriesStorage::source() const
{
    return SeriesSource { .address = m_state->address, .hold = m_state };
}

} // namespace MayaFlux::Portal::Forma::Plot
