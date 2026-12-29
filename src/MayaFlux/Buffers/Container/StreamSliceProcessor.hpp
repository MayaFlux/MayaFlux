#pragma once

#include "MayaFlux/Buffers/BufferProcessor.hpp"
#include "MayaFlux/Kakshya/Processors/CursorAccessProcessor.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux::Buffers {

/**
 * @class StreamSliceProcessor
 * @brief BufferProcessor that drives a pool of independent StreamSlices against
 *        DynamicSoundStream instances, mixing results into the attached AudioBuffer
 *        each processing cycle.
 *
 * Each slot owns a CursorAccessProcessor responsible for cursor advancement,
 * loop wrapping, speed scaling, and dynamic slot allocation on the stream.
 * StreamSlice acts as a region descriptor only -- cursor state is internal to
 * the per-slot processor. Multiple StreamSliceProcessor instances may reference
 * the same DynamicSoundStream without contention; each allocates an independent
 * dynamic slot via DynamicSoundStream::allocate_dynamic_slot().
 *
 * load() must be called after attachment to a buffer. Attachment populates the
 * frame block size used to construct the per-slot CursorAccessProcessor. Calling
 * load() before attachment is a no-op with an error log.
 *
 * Slots may be loaded and replayed while the buffer is processed. A block in
 * progress finishes with the readers it began with, and the next one has the new.
 *
 * Inactive slots contribute silence. Active slot outputs are accumulated into
 * the buffer in index order with no further scaling applied here beyond what
 * CursorAccessProcessor produces.
 */
class MAYAFLUX_API StreamSliceProcessor : public BufferProcessor {
public:
    StreamSliceProcessor() = default;
    ~StreamSliceProcessor() override = default;

    void on_attach(const std::shared_ptr<Buffer>& buffer) override;
    void on_detach(const std::shared_ptr<Buffer>& buffer) override;
    void processing_function(const std::shared_ptr<Buffer>& buffer) override;
    [[nodiscard]] bool is_compatible_with(const std::shared_ptr<Buffer>& buffer) const override;

    /**
     * @brief Assign a StreamSlice to a slot.
     *
     * Must be called after the processor is attached to a buffer, as the
     * buffer's frame count is required to configure the CursorAccessProcessor.
     * Calling load() before attachment is a no-op with an error log.
     *
     * Constructs a CursorAccessProcessor owned by this slot, attaches it to
     * the slice's stream, and configures the loop region from the slice's
     * Region. Any previously loaded slot processor is detached first, and a
     * reference slice() gave to the slot's former slice ends with it.
     * The slot is left inactive; call bind() to start playback.
     * Grows the slot pool if index exceeds the current size.
     *
     * @param index The slot is left inactive; call bind() to start playback.
     * @param slice StreamSlice describing the stream and region.
     */
    void load(size_t index, Kakshya::StreamSlice slice);

    /**
     * @brief load() with the slice the slot already has, keeping references to it.
     *
     * Gives the slot a new reader, so a stream set through slice() is taken up. The
     * slot is left inactive.
     *
     * @param index Slot index, already loaded.
     */
    void reload(size_t index);

    /**
     * @brief Activate a slot, resetting its processor cursor to region start.
     *
     * The slice's current region, speed, looping and loop count are applied
     * first. The same parameters are re-applied every block, so edits made
     * through slice() take effect on a playing voice at the next block.
     * @param index Slot index
     * @param offset Frames from the start of the next block at which the voice
     *        begins to sound. An offset past one block waits whole blocks.
     */
    void bind(size_t index, uint32_t offset = 0);

    /**
     * @brief Deactivate a slot, stopping its processor without resetting the cursor.
     * @param index Slot index.
     */
    void unbind(size_t index);

    /**
     * @brief Bind a loaded slot to a region: an idle one, else the one started longest ago.
     *
     * The slot keeps everything else its slice carries (speed, scale, envelope, looping,
     * source channel), so voices are loaded up front with what every reading shares and
     * this points one at where to read. Slots are never made here. A slot taken while it
     * sounds is cut at the new start, or released over set_release() frames.
     *
     * @param region Its coordinates are the frames and channels the voice reads, as StreamSlice::region.
     * @param offset As bind().
     * @return The slot started, or nothing when no slot is loaded.
     */
    std::optional<size_t> start(const Kakshya::Region& region, uint32_t offset = 0);

    /**
     * @brief start() with the voice's scale set to a level, so a reading sounds on several
     *        outputs' processors each at its own level.
     */
    std::optional<size_t> start(const Kakshya::Region& region, uint32_t offset, double level);

    /**
     * @brief start() with a level and an envelope of its own, so each reading has its own shape.
     *
     * The envelope stays on the slot for the readings after it, as one set through slice() does.
     * A null envelope leaves the slot's.
     */
    std::optional<size_t> start(const Kakshya::Region& region, uint32_t offset, double level,
        std::shared_ptr<const Kinesis::TimeMap> envelope);

    /**
     * @brief Frames over which a slot taken by start() while it sounds fades out.
     *
     * The reading it had plays on under the new one until the new one's first frame, then
     * falls to silence over this many frames. Zero, the default, cuts it. A slot taken again
     * while it is still fading cuts that fade. Each loaded slot holds a second reader while
     * this is above zero, so it is set before playing, not from the processing thread.
     */
    void set_release(uint32_t frames);

    /**
     * @brief A slot's slice, for editing in place.
     *
     * The reference lasts until another slice is loaded into the slot or the processor is
     * detached. Loading other slots and reload() leave it valid.
     */
    [[nodiscard]] Kakshya::StreamSlice& slice(size_t index) { return *(*m_slots.read())[index]->slice; }
    [[nodiscard]] const Kakshya::StreamSlice& slice(size_t index) const { return *(*m_slots.read())[index]->slice; }

    /**
     * @brief The source frame a slot's next block reads from. It moves a block at a time.
     *
     * A stopped slot keeps where it was and one that ended is back at its region's start.
     *
     * @return Nothing for a slot with no slice loaded.
     */
    [[nodiscard]] std::optional<uint64_t> position(size_t index) const
    {
        const auto slot = slot_at(index);
        return slot && slot->proc ? std::optional(slot->proc->cursor()) : std::nullopt;
    }

    /**
     * @brief How far into its time map a slot has got. See CursorAccessProcessor::map_elapsed.
     * @return Nothing for a slot with no slice loaded.
     */
    [[nodiscard]] std::optional<uint64_t> map_elapsed(size_t index) const
    {
        const auto slot = slot_at(index);
        return slot && slot->proc ? std::optional(slot->proc->map_elapsed()) : std::nullopt;
    }

    /**
     * @brief The source frames a slot read in the last block, as CursorAccessProcessor::visited gives them.
     * @return Empty for a slot that did not sound in that block.
     */
    [[nodiscard]] std::span<const std::pair<uint64_t, uint64_t>> visited(size_t index) const
    {
        const auto slot = slot_at(index);
        if (!slot) {
            return {};
        }
        return slot->visited;
    }

    /**
     * @brief Check if any slot is active or still fading out after start() took it.
     * @return True if any slot sounds, false if all are silent.
     */
    [[nodiscard]] bool any_active() const;

    /**
     * @brief Frames of the buffer it was attached to, the block an offset counts in. Zero before attachment.
     */
    [[nodiscard]] uint32_t frames_per_block() const { return m_frames_per_block; }

    /**
     * @brief Get the current number of slots.
     * @return The number of slots currently allocated.
     */
    [[nodiscard]] size_t slot_count() const { return m_slots.read()->size(); }

    /**
     * @brief Register a callback fired when a slot's one-shot playback ends.
     * @param cb Invoked with the slot index. Called from the processing thread.
     */
    void set_on_end(std::function<void(size_t)> cb) { m_on_end = std::move(cb); }

private:
    struct Fading {
        std::shared_ptr<Kakshya::CursorAccessProcessor> proc;
        std::shared_ptr<const Kinesis::TimeMap> envelope;
        std::optional<uint32_t> source_channel;
        double scale {};
        uint64_t played {};
        uint32_t offset {};
        uint32_t length {};
        uint32_t left {};
    };

    struct Slot {
        Slot() = default;
        ~Slot();

        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;
        Slot(Slot&&) = delete;
        Slot& operator=(Slot&&) = delete;

        std::shared_ptr<Kakshya::StreamSlice> slice { std::make_shared<Kakshya::StreamSlice>() };
        std::shared_ptr<Kakshya::DynamicSoundStream> stream; ///< The one the readers are attached to
        std::shared_ptr<Kakshya::CursorAccessProcessor> proc;
        uint64_t played {};
        uint32_t offset {};
        uint64_t started {};
        Fading fading;
        std::vector<std::pair<uint64_t, uint64_t>> visited;
    };

    using Slots = std::vector<std::shared_ptr<Slot>>;

    Memory::SnapshotCell<Slots> m_slots { Slots {} };
    std::function<void(size_t)> m_on_end;
    uint32_t m_frames_per_block {};
    uint32_t m_release {};
    uint64_t m_starts {};
    std::vector<double> m_read;

    [[nodiscard]] std::shared_ptr<Slot> slot_at(size_t index) const;
    void put(size_t index, const std::shared_ptr<Slot>& slot);
    void place(size_t index, const std::shared_ptr<Kakshya::StreamSlice>& slice);
    [[nodiscard]] std::optional<size_t> idle_or_oldest() const;
    [[nodiscard]] std::shared_ptr<Kakshya::CursorAccessProcessor> make_reader(size_t index, const Kakshya::StreamSlice& slice,
        const std::shared_ptr<Kakshya::DynamicSoundStream>& stream);
    bool read(Kakshya::CursorAccessProcessor& proc, Kakshya::DynamicSoundStream& stream, uint32_t channel, size_t frames);
};

} // namespace MayaFlux::Buffers
