#pragma once

#include "RootAudioBuffer.hpp"

namespace MayaFlux::Buffers {

/**
 * @class RootParallelAudioBuffer
 * @brief Root buffer of an AUDIO_PARALLEL unit
 *
 * Mixes its children exactly as RootAudioBuffer does, but prefers the
 * AUDIO_PARALLEL token and does not police the default processor token of its
 * children, so a CPU source and a GPU compute child can share the same root.
 *
 * Each completed cycle is published as the next block of a ring, stamped with
 * its absolute sample position, so blocks follow one another with no gap and
 * no overlap. The first block starts at the reader's playhead at that moment.
 * A reader asks for the samples at a position with read_at(); a block whose
 * stamp is not that position, because it has not landed yet, reads as silence
 * and the read counts as late. Time is kept and the late content is lost: a
 * producer that finds the reader past its next position resumes at the first
 * block position at or after the playhead, so it is on time again at once. The
 * producer never overwrites a block the reader has not passed: a cycle that
 * finds the ring full is dropped and counted.
 *
 * One thread processes and one thread reads. The audio subsystem reads every
 * channel of the unit at one position per callback and starts only once each
 * has landed the buffer manager's parallel lead; the graphics subsystem
 * produces until each is that lead ahead of its playhead
 * (BufferManager::set_parallel_lead_blocks).
 */
class MAYAFLUX_API RootParallelAudioBuffer : public RootAudioBuffer {
public:
    /** @brief Blocks the ring holds. A lead is at most one less. */
    static constexpr uint32_t k_capacity_blocks = 64;

    /**
     * @brief Creates a parallel root buffer for a channel
     * @param channel_id Channel identifier
     * @param num_samples Buffer capacity in samples (default: 512)
     */
    RootParallelAudioBuffer(uint32_t channel_id, uint32_t num_samples = 512);

    /**
     * @brief Resizes the root and empties the ring
     *
     * The next block starts at the playhead. Not safe while a reader is active.
     */
    void resize(uint32_t num_samples) override;

    /**
     * @brief Publishes the finished mix as the block after the last one published
     */
    void handle_cycle_complete() override;

    /**
     * @brief The next block at this root's own playhead, as read_at() reads it
     * @return A span valid until the next read on this root
     */
    [[nodiscard]] std::span<const double> read_block() override;

    /**
     * @brief The samples from @p position, silent where no block has landed
     * @param position Absolute sample position. Must not be below the end of the previous read.
     * @param frames Samples to read
     * @return A span of @p frames samples, valid until the next read on this root
     *
     * Moves the playhead to @p position plus @p frames, which frees the blocks
     * before it for the producer. Reader thread only.
     */
    [[nodiscard]] std::span<const double> read_at(uint64_t position, uint32_t frames);

    /**
     * @brief One past the last sample position published, zero before the first block
     */
    [[nodiscard]] uint64_t landed_end() const;

    /**
     * @brief The position the reader has read up to
     */
    [[nodiscard]] uint64_t playhead() const;

    /**
     * @brief Generation of the newest block the last read used
     * @return Zero before any landed block was read; the first block is one.
     * Reader thread only.
     */
    [[nodiscard]] uint64_t block_generation() const;

    /** @brief Reads that found at least one sample's block not landed */
    [[nodiscard]] uint64_t late_reads() const;

    /** @brief Cycles dropped because the ring was full */
    [[nodiscard]] uint64_t dropped_blocks() const;

    /** @brief Block positions the producer jumped over because the reader had passed them */
    [[nodiscard]] uint64_t skipped_blocks() const;

private:
    static constexpr uint64_t k_empty = std::numeric_limits<uint64_t>::max();

    uint32_t m_block {};
    std::vector<double> m_ring;
    std::unique_ptr<std::atomic<uint64_t>[]> m_stamps;
    std::vector<double> m_scratch;

    std::atomic<uint64_t> m_origin { 0 };
    std::atomic<uint64_t> m_landed { 0 };
    std::atomic<uint64_t> m_playhead { 0 };
    std::atomic<uint64_t> m_late { 0 };
    std::atomic<uint64_t> m_dropped { 0 };
    std::atomic<uint64_t> m_skipped { 0 };

    uint64_t m_next { 0 };
    bool m_started { false };
    uint64_t m_generation { 0 };

    void reset_ring(uint32_t num_samples);
};

}
