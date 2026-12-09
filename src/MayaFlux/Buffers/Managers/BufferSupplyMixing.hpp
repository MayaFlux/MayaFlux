#pragma once

#include "MayaFlux/Core/ProcessingTokens.hpp"
#include "MayaFlux/Nodes/NodeSpec.hpp"

namespace MayaFlux::Buffers {

class AudioBuffer;
class TokenUnitManager;
class BufferAccessControl;

/**
 * @class BufferSupplyMixing
 * @brief External buffer supply, mixing, and interleaved data I/O
 *
 * Manages operations for supplying external buffers to channels, mixing buffers,
 * and converting between interleaved and channel-separated formats. This enables
 * advanced routing patterns where the same buffer feeds multiple channels,
 * or data is imported/exported in different formats.
 *
 * Design Principles:
 * - Token-aware: Routes operations to appropriate tokens
 * - Format-agnostic: Handles both channel-separated and interleaved data
 * - Mixing coordination: Uses MixProcessor for proper signal combining
 * - Single responsibility: Only handles supply/mixing/format operations
 *
 * This class encapsulates all buffer supply and data I/O logic.
 */
class MAYAFLUX_API BufferSupplyMixing {
public:
    /**
     * @brief Creates a new supply/mixing control handler
     * @param unit_manager Reference to the TokenUnitManager
     * @param access_control Reference to the BufferAccessControl
     */
    BufferSupplyMixing(TokenUnitManager& unit_manager, BufferAccessControl& access_control);

    ~BufferSupplyMixing() = default;

    // =========================================================================
    // Buffer Supply and Mixing
    // =========================================================================

    /**
     * @brief Supplies an external audio buffer to a specific token and channel
     * @param buffer Buffer to supply
     * @param token Processing domain
     * @param channel Channel index
     * @param mix Mix level (default: 1.0)
     * @param force If true, forces supply even if buffer is already registered (default: false)
                    The guard exists to prevent accidental multiple registrations of the same buffer to the same channel,
                    which can cause unintended mixing behavior. Setting force to true allows bypassing this guard when intentional.
     * @return True if the buffer was successfully supplied, false otherwise
     *
     * The buffer data is added, mixed, and normalized at the end of the processing
     * chain of the channel's root buffer, but before final processing. This is
     * useful when one AudioBuffer needs to be supplied to multiple channels.
     */
    bool supply_audio_buffer_to(
        const std::shared_ptr<AudioBuffer>& buffer,
        ProcessingToken token,
        uint32_t channel,
        double mix = 1.0, bool force = false);

    /**
     * @brief Removes a previously supplied buffer from a token and channel
     * @param buffer Buffer to remove
     * @param token Processing domain
     * @param channel Channel index
     * @return True if the buffer was successfully removed, false otherwise
     *
     * Cleans up the mixing relationship between the supplied buffer and the target channel.
     */
    bool remove_supplied_audio_buffer(
        const std::shared_ptr<AudioBuffer>& buffer,
        ProcessingToken token,
        uint32_t channel);

    // =========================================================================
    // Interleaved Data I/O
    // =========================================================================

    /**
     * @brief Fills audio token channels from interleaved source data
     * @param interleaved_data Source interleaved data buffer
     * @param num_frames Number of frames to process
     * @param token Processing domain
     * @param num_channels Number of channels in the interleaved data
     *
     * Takes interleaved data (like typical audio file format or hardware I/O)
     * and distributes it to the token's channels.
     */
    void fill_audio_from_interleaved(
        const double* interleaved_data,
        uint32_t num_frames,
        ProcessingToken token,
        uint32_t num_channels);

    /**
     * @brief Fills interleaved buffer from audio token channels
     * @param interleaved_data Target interleaved data buffer
     * @param num_frames Number of frames to process
     * @param token Processing domain
     * @param num_channels Number of channels to interleave
     *
     * Takes channel-separated data from the token and interleaves it into
     * a single buffer (like typical audio file format or hardware I/O).
     */
    void fill_audio_interleaved(
        double* interleaved_data,
        uint32_t num_frames,
        ProcessingToken token,
        uint32_t num_channels) const;

    // =========================================================================
    // Buffer Cloning
    // =========================================================================

    /**
     * @brief Clones an audio buffer for each channel in the specified list
     * @param buffer Buffer to clone
     * @param channels Vector of channel indices to clone for
     * @param token Processing domain
     *
     * Creates a new buffer for each specified channel, copying the structure
     * but maintaining independent data. Useful for multi-channel processing
     * where each channel needs its own processing chain.
     */
    std::vector<std::shared_ptr<AudioBuffer>> clone_audio_buffer_for_channels(
        const std::shared_ptr<AudioBuffer>& buffer,
        const std::vector<uint32_t>& channels,
        ProcessingToken token);

    /**
     * @brief Sets how much of a buffer reaches each named channel over time.
     * @param buffer Buffer to route, one a channel owns or one only supplied to channels
     * @param weights Each channel named and its weight over seconds since this call; channels not named keep what they have
     * @param seconds Seconds the maps are read for, after which each channel holds what it reached; infinite to read
     *        them until the channel is routed again
     * @param every_sample Read the maps at every sample, one call each, instead of at block ends with a ramp between
     * @param token Processing domain
     *
     * The weight on the channel that owns the buffer scales it in that channel's
     * root; on any other channel the buffer is supplied there and the weight scales
     * the supply, times any level it was supplied at. When the maps end, a supply
     * held at 0 is removed, and when the owning channel is held at 0 and exactly one
     * other channel holds the buffer, that channel takes it over.
     */
    void route_buffer_to_channels(
        const std::shared_ptr<AudioBuffer>& buffer,
        Nodes::ChannelWeights weights,
        double seconds,
        bool every_sample,
        ProcessingToken token);

    /**
     * @brief Moves a buffer to another channel with a crossfade over blocks
     * @param buffer Buffer to route
     * @param target_channel Destination channel
     * @param fade_cycles Blocks to fade over, at least one
     * @param token Processing domain
     *
     * The owning channel falls from its present weight to 0 and the target rises
     * to 1 in a straight line, through route_buffer_to_channels, and the target
     * then owns the buffer.
     */
    void route_buffer_to_channel(
        const std::shared_ptr<AudioBuffer>& buffer,
        uint32_t target_channel,
        uint32_t fade_cycles,
        ProcessingToken token);

    /**
     * @brief Updates routing states for all buffers undergoing transitions
     * @param token Processing domain to update
     *
     * Should be called once per processing cycle to advance routing fade states.
     */
    void update_routing_states_for_cycle(ProcessingToken token);

    /**
     * @brief Cleans up completed routing transitions
     * @param token Processing domain to clean up
     *
     * Removes buffers from old channels and finalizes registration to new channels
     * after fade completion.
     */
    void cleanup_completed_routing(ProcessingToken token);

private:
    /// Reference to the token/unit manager
    TokenUnitManager& m_unit_manager;

    /// Reference to the buffer access control
    BufferAccessControl& m_access_control;

    /// Cycles of routing updated, so a buffer reached through several roots is updated once a cycle
    uint64_t m_routing_cycle {};

    /// The channels a buffer is in: the one owning it and each it is supplied to, one bit each
    [[nodiscard]] uint32_t channels_of(const std::shared_ptr<AudioBuffer>& buffer, ProcessingToken token) const;

    /// Call visit once with each routed buffer of a token, owned or supplied
    template <typename Visit>
    void each_routed(ProcessingToken token, Visit&& visit);
};

} // namespace MayaFlux::Buffers
