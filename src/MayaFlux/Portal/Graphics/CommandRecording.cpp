#include "CommandRelay.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Graphics {

namespace {

    /** What a piece is, in one number: one of these, or the point of its submission. */
    constexpr uint64_t k_unsubmitted = 0;
    constexpr uint64_t k_failed = std::numeric_limits<uint64_t>::max();
    constexpr uint64_t k_nothing_to_run = k_failed - 1;

    constexpr uint32_t k_value_bits = 62;
    static_assert(Core::k_max_timelines <= 3, "a fourth timeline would share its numbers with k_failed");

    [[nodiscard]] uint64_t pack(Core::TimelinePoint point)
    {
        return (static_cast<uint64_t>(point.timeline) << k_value_bits) | point.value;
    }

    [[nodiscard]] Core::TimelinePoint unpack(uint64_t state)
    {
        return { .timeline = static_cast<uint32_t>(state >> k_value_bits), .value = state & ((uint64_t { 1 } << k_value_bits) - 1) };
    }

    /** Releases of submitted pieces, given to the relay when the submission is over, whichever way it ends. */
    struct HandedOver {
        std::vector<std::function<void()>> releases;

        HandedOver() = default;
        HandedOver(const HandedOver&) = delete;
        HandedOver& operator=(const HandedOver&) = delete;
        HandedOver(HandedOver&&) = delete;
        HandedOver& operator=(HandedOver&&) = delete;

        ~HandedOver()
        {
            for (auto& release : releases)
                get_command_relay().release_after_submit(std::move(release));
        }
    };

}

//==============================================================================
// Recorded pieces
//==============================================================================

CommandRelay::Piece::Piece(bool compute_isolated)
    : m_compute_isolated(compute_isolated)
{
}

CommandRelay::Piece::~Piece()
{
    auto& relay = get_command_relay();
    if (!relay.is_initialized())
        return;

    if (m_cmd != INVALID_COMMAND_BUFFER)
        relay.retire_after_submit(std::span { &m_cmd, 1 });
    for (auto& release : m_releases)
        relay.release_after_submit(std::move(release));
}

CommandBufferID CommandRelay::Piece::command()
{
    if (m_cmd == INVALID_COMMAND_BUFFER)
        m_cmd = get_command_relay().begin_compute_commands(m_compute_isolated);
    return m_cmd;
}

void CommandRelay::Piece::release_after(std::function<void()> release)
{
    if (release)
        m_releases.push_back(std::move(release));
}

bool CommandRelay::Piece::is_submitted() const noexcept
{
    const uint64_t state = m_state.load(std::memory_order_acquire);
    return state != k_unsubmitted && state != k_failed;
}

bool CommandRelay::Piece::has_failed() const noexcept
{
    return m_state.load(std::memory_order_acquire) == k_failed;
}

void CommandRelay::Piece::settle(uint64_t state) noexcept
{
    m_state.store(state, std::memory_order_release);
    m_state.notify_all();
}

uint64_t CommandRelay::Piece::settled() const noexcept
{
    m_state.wait(k_unsubmitted, std::memory_order_acquire);
    return m_state.load(std::memory_order_acquire);
}

//==============================================================================
// Recording
//==============================================================================

CommandRelay::Recording::Recording(bool compute_isolated)
    : m_compute_isolated(compute_isolated)
{
}

CommandRelay::Recording::~Recording()
{
    if (!get_command_relay().is_initialized())
        return;

    wait();
}

CommandBufferID CommandRelay::Recording::command()
{
    auto open = m_cmd.load(std::memory_order_acquire);
    if (open == INVALID_COMMAND_BUFFER) {
        open = get_command_relay().begin_compute_commands(m_compute_isolated);
        m_cmd.store(open, std::memory_order_release);
    }
    return open;
}

std::shared_ptr<CommandRelay::Piece> CommandRelay::Recording::begin_piece() const
{
    return std::make_shared<Piece>(m_compute_isolated);
}

void CommandRelay::Recording::append(const std::shared_ptr<Piece>& piece)
{
    if (piece->m_cmd != INVALID_COMMAND_BUFFER) {
        record_closing_barrier(piece->m_cmd);
        if (m_host_consumed)
            get_command_relay().set_host_consumed(piece->m_cmd);
    }
    piece->m_recording = this;
    m_pieces.push(piece);
}

void CommandRelay::Recording::take_releases(Piece& piece)
{
    m_releases.drain([&piece](std::vector<std::function<void()>> releases) {
        std::ranges::move(releases, std::back_inserter(piece.m_releases));
    });
}

void CommandRelay::Recording::close_command()
{
    if (!has_open_command())
        return;

    const auto piece = begin_piece();
    piece->m_cmd = m_cmd.load(std::memory_order_acquire);
    take_releases(*piece);
    append(piece);
    m_cmd.store(INVALID_COMMAND_BUFFER, std::memory_order_release);
}

void CommandRelay::Recording::push(const std::shared_ptr<Piece>& piece)
{
    if (!piece)
        return;

    if (piece->m_compute_isolated != m_compute_isolated) {
        error<std::invalid_argument>(
            Journal::Component::Portal,
            Journal::Context::API,
            std::source_location::current(),
            "CommandRelay: a piece and its recording must agree on compute isolation");
    }

    close_command();
    append(piece);
}

void CommandRelay::Recording::release_after(std::function<void()> release)
{
    if (!release)
        return;

    if (has_open_command()) {
        m_releases.push(std::move(release));
        return;
    }

    const bool idle = m_pieces.empty();
    const auto piece = begin_piece();
    piece->release_after(std::move(release));
    append(piece);
    if (idle)
        submit_pieces();
}

void CommandRelay::Recording::submit_batch(
    const std::vector<std::shared_ptr<Piece>>& batch, std::vector<std::function<void()>>& releases)
{
    uint64_t state = k_failed;
    const auto settle = [&] {
        for (const auto& piece : batch) {
            std::ranges::move(piece->m_releases, std::back_inserter(releases));
            piece->m_releases.clear();
            piece->settle(state);
        }
    };

    try {
        std::vector<CommandBufferID> commands;
        commands.reserve(batch.size());
        for (const auto& piece : batch) {
            if (piece->m_cmd != INVALID_COMMAND_BUFFER)
                commands.push_back(std::exchange(piece->m_cmd, INVALID_COMMAND_BUFFER));
        }

        auto& relay = get_command_relay();
        if (commands.empty()) {
            state = k_nothing_to_run;
        } else if (const auto fence = relay.submit_async(commands); fence != INVALID_FENCE) {
            state = pack(relay.fence_point(fence));
            m_point.store(state, std::memory_order_release);
            relay.release_fence(m_last.exchange(fence, std::memory_order_acq_rel));
        } else {
            relay.retire_after_submit(commands);
            MF_ERROR(Journal::Component::Portal, Journal::Context::API,
                "CommandRelay: failed to submit recorded dispatches");
        }
    } catch (...) {
        settle();
        error_rethrow(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "CommandRelay: submitting recorded work failed");
    }
    settle();
}

bool CommandRelay::Recording::submit_pieces()
{
    if (!m_releases.empty()) {
        const auto piece = begin_piece();
        take_releases(*piece);
        if (!has_open_command()) {
            append(piece);
        } else {
            for (auto& release : std::exchange(piece->m_releases, {}))
                m_releases.push(std::move(release));
        }
    }

    HandedOver handed;
    return m_pieces.drain([this, &handed](const std::vector<std::shared_ptr<Piece>>& batch) {
        submit_batch(batch, handed.releases);
    });
}

FenceID CommandRelay::Recording::submit()
{
    close_command();
    if (!submit_pieces()) {
        const auto last = begin_piece();
        append(last);
        submit_pieces();
        static_cast<void>(last->settled());
    }
    return m_last.load(std::memory_order_acquire);
}

bool CommandRelay::Recording::is_complete(FenceID fence)
{
    if (fence == INVALID_FENCE || m_last.load(std::memory_order_acquire) == INVALID_FENCE)
        return true;
    return get_command_relay().is_complete(unpack(m_point.load(std::memory_order_acquire)));
}

bool CommandRelay::Recording::is_complete(const Piece& piece) const
{
    const uint64_t state = piece.m_state.load(std::memory_order_acquire);
    if (state == k_unsubmitted)
        return false;
    if (state == k_failed || state == k_nothing_to_run)
        return true;
    return get_command_relay().is_complete(unpack(state));
}

void CommandRelay::Recording::wait()
{
    auto fence = submit();
    if (fence == INVALID_FENCE)
        return;

    auto& relay = get_command_relay();
    relay.wait_for(unpack(m_point.load(std::memory_order_acquire)));
    if (m_last.compare_exchange_strong(fence, INVALID_FENCE, std::memory_order_acq_rel))
        relay.release_fence(fence);
}

bool CommandRelay::Recording::start(const Piece& piece)
{
    if (piece.m_recording != this) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "CommandRelay: a piece is waited for where it was pushed, and this one was not pushed here");
        return false;
    }

    submit_pieces();
    return piece.settled() != k_failed;
}

bool CommandRelay::Recording::wait(const Piece& piece)
{
    if (!start(piece))
        return false;

    if (const uint64_t state = piece.settled(); state != k_nothing_to_run)
        get_command_relay().wait_for(unpack(state));
    return true;
}

void CommandRelay::Recording::record_closing_barrier(CommandBufferID cmd_id)
{
    get_command_relay().memory_barrier(
        cmd_id,
        vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite,
        vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eHostRead,
        vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer,
        vk::PipelineStageFlagBits2::eAllCommands | vk::PipelineStageFlagBits2::eHost);
}

} // namespace MayaFlux::Portal::Graphics
