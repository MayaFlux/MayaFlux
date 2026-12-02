#include "SeriesTable.hpp"

#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Buffers {

SeriesTable::SeriesTable()
    : m_used(k_capacity, 0)
{
    const std::vector<uint8_t> zeros(static_cast<size_t>(k_capacity) * sizeof(SeriesRow), 0);
    m_address = allocate_address_slot(m_slot, zeros.data(), zeros.size());
    if (m_address == 0) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "SeriesTable: {} bytes of device memory could not be allocated", zeros.size());
    }

    m_free.reserve(k_capacity);
    for (uint32_t i = k_capacity; i > 0; --i) {
        m_free.push_back(i - 1);
    }
}

SeriesTable::~SeriesTable()
{
    retire_slot(m_slot);
}

std::optional<uint32_t> SeriesTable::add(const SeriesRow& row)
{
    if (!valid() || m_free.empty()) {
        return std::nullopt;
    }
    const uint32_t index = m_free.back();
    m_free.pop_back();
    m_used[index] = 1;
    ++m_live;
    set(index, row);
    return index;
}

bool SeriesTable::set(uint32_t index, const SeriesRow& row)
{
    if (index >= k_capacity || m_used[index] == 0) {
        return false;
    }
    auto* at = static_cast<uint8_t*>(m_slot.mapped_ptr) + static_cast<size_t>(index) * sizeof(SeriesRow);
    std::memcpy(at, &row, sizeof(SeriesRow));
    return true;
}

std::optional<SeriesRow> SeriesTable::get(uint32_t index) const
{
    if (index >= k_capacity || m_used[index] == 0) {
        return std::nullopt;
    }
    SeriesRow row;
    const auto* at = static_cast<const uint8_t*>(m_slot.mapped_ptr) + static_cast<size_t>(index) * sizeof(SeriesRow);
    std::memcpy(&row, at, sizeof(SeriesRow));
    return row;
}

void SeriesTable::release(uint32_t index)
{
    if (index >= k_capacity || m_used[index] == 0) {
        return;
    }
    m_used[index] = 0;
    --m_live;
    m_free.push_back(index);
}

} // namespace MayaFlux::Buffers
