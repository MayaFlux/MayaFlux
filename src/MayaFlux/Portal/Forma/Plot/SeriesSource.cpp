#include "SeriesSource.hpp"

#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Buffers/VKBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma::Plot {

SeriesSource SeriesSource::of(
    const std::shared_ptr<Buffers::VKBuffer>& buffer, Kakshya::GpuDataFormat format, uint32_t records, uint32_t width)
{
    const uint64_t address = buffer ? buffer->get_device_address() : 0;
    if (address == 0) {
        return {};
    }
    return SeriesSource {
        .address = address,
        .hold = buffer,
        .format = format,
        .records = records,
        .width = width,
        .record_stride = width,
    };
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
    if (elements == 0 || elements > std::numeric_limits<uint32_t>::max()) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::BufferManagement,
            std::source_location::current(), "SeriesStorage: a capacity of {} elements cannot be addressed", elements);
    }
    if (!detail::series_readable(format)) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::BufferManagement,
            std::source_location::current(),
            "SeriesStorage: element format {} is not readable, use FLOAT32, FLOAT64 or VEC2_U32",
            static_cast<int>(format));
    }
    const size_t bytes = elements * Kakshya::gpu_data_format_bytes(format);
    const std::vector<uint8_t> zeros(bytes, 0);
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
    return SeriesSource {
        .address = m_state->address,
        .hold = m_state,
        .format = m_state->format,
        .records = static_cast<uint32_t>(m_state->elements),
    };
}

} // namespace MayaFlux::Portal::Forma::Plot
