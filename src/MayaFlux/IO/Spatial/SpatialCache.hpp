#pragma once

#include "MayaFlux/Kakshya/NDData/SpatialAccess.hpp"
#include "MayaFlux/Kinesis/Temporal/TimeSampling.hpp"

namespace MayaFlux::IO {

/**
 * @struct SpatialSample
 * @brief One sample's worth of data for one named stream, borrowed.
 *
 * topology decides which of the remaining fields apply:
 *   POINT_LIST: ids/velocities meaningful, vertex_counts_per_curve must be
 *               empty (every position is its own point).
 *   LINE_LIST / LINE_STRIP: vertex_counts_per_curve required (its sum must
 *               equal positions.size()), ids/velocities must be empty
 *               (Alembic's Curves schema has neither).
 * Any other topology is rejected: triangle data belongs to ModelWriter, not
 * this class.
 */
struct SpatialSample {
    Portal::Graphics::PrimitiveTopology topology {};
    std::span<const glm::vec3> positions;
    std::span<const int32_t> vertex_counts_per_curve;
    std::span<const uint64_t> ids;
    std::span<const glm::vec3> velocities;
    std::span<const Kakshya::SpatialAttribute> attributes;

    /**
     * @brief A SpatialData holding a copy of everything this sample borrows, its
     *        vertex columns filled from the attributes.
     */
    [[nodiscard]] Kakshya::SpatialData to_data() const
    {
        Kakshya::SpatialData data {
            .topology = topology,
            .vertices = positions
                | std::views::transform([](const glm::vec3& p) { return Kakshya::Vertex { .position = p }; })
                | std::ranges::to<std::vector>(),
            .vertex_counts_per_curve = { vertex_counts_per_curve.begin(), vertex_counts_per_curve.end() },
            .ids = { ids.begin(), ids.end() },
            .velocities = { velocities.begin(), velocities.end() },
            .attributes = { attributes.begin(), attributes.end() },
        };
        Kakshya::fill_spatial_columns(data);
        return data;
    }
};

/**
 * @class SpatialCache
 * @brief Alembic-backed writer for time-sampled spatial entity state:
 *        particle systems, point clouds, inferred topology, and any other
 *        positions-plus-named-attributes-over-time source.
 *
 * Named after what it does, not the backend library or one data shape:
 * this is a cache of spatial state over time, not "the Alembic class."
 * Alembic is an implementation detail hidden behind Impl, the same
 * convention ModelReader uses to keep Assimp headers out of its own
 * public interface.
 *
 * Deliberately not registry-dispatched like ModelWriter/VolumeWriter: those
 * registries exist because several backend libraries could plausibly
 * implement the same format-agnostic contract. No second library writes
 * .abc files, so a registry here would be indirection with nothing to
 * dispatch between.
 *
 * Each named stream keeps its own Alembic sample count: calling write()
 * for a given stream_name appends one sample to that stream's own
 * timeline. There is no separate "advance time" step; Alembic's own
 * OTypedSchema::set() is what appends, and calling it once per capture
 * tick per stream already produces the sequence. Streams written at
 * different cadences (e.g. particles every frame, bonds only when they
 * change) simply end up with different sample counts on their own
 * timelines, which Alembic permits.
 *
 * Object-level metadata (write_metadata) is Alembic MetaData, fixed at the
 * point a stream's underlying object is first created and not
 * retroactively settable by Alembic's own API. Call write_metadata for a
 * stream_name before its first write() call for the tags to take effect;
 * calling it after is logged and ignored.
 *
 * When each sample was taken is set the same way, with set_times(). A stream given
 * none has one second between samples, Alembic's own default, and a program that
 * reads the file plays it one sample a second.
 *
 * Usage:
 * @code
 * IO::SpatialCache cache;
 * cache.open("swarm.abc");
 *
 * cache.write_metadata("particles", { { "operator", "PhysicsOperator" } });
 * cache.write("particles", {
 *     .topology = Portal::Graphics::PrimitiveTopology::POINT_LIST,
 *     .positions = positions,
 *     .ids = ids,
 *     .attributes = attributes,
 * });
 * // ... one write() call per capture tick ...
 *
 * cache.close();
 * @endcode
 */
class MAYAFLUX_API SpatialCache {
public:
    SpatialCache();
    ~SpatialCache();

    SpatialCache(const SpatialCache&) = delete;
    SpatialCache& operator=(const SpatialCache&) = delete;
    SpatialCache(SpatialCache&&) noexcept;
    SpatialCache& operator=(SpatialCache&&) noexcept;

    /**
     * @brief Open an Alembic archive for writing, Ogawa backend.
     * @param filepath Destination path. Anchored via resolve_write_path.
     * @return True on success. On failure call get_last_error().
     */
    bool open(const std::string& filepath);

    /**
     * @brief Append one sample to a named stream.
     *
     * Creates the stream's underlying Alembic object on first call for
     * this stream_name (applying any tags queued by write_metadata) and
     * declares each attribute's OGeomParam at that point. Subsequent calls
     * for the same stream_name must keep passing the same topology and the
     * same attributes (same names, types, scopes, same order): declaration
     * is one-time, only values change per sample.
     *
     * @param stream_name Name this stream is written under.
     * @param sample      This sample's data. See SpatialSample's own doc
     *                    for which fields apply to which topology.
     * @return True on success. On failure call get_last_error().
     */
    bool write(const std::string& stream_name, const SpatialSample& sample);

    /**
     * @brief Queue object-level metadata tags for a named stream.
     *
     * Must be called before that stream_name's first write() call: Alembic
     * MetaData is fixed at object creation and cannot be changed
     * afterward. A call arriving after the stream's object already exists
     * is logged and has no effect.
     *
     * @param stream_name Stream these tags apply to.
     * @param tags        Key-value pairs, e.g. run parameters
     *                    (gravity, bounds, rule shader name).
     * @return True if queued. False only if the stream's object was
     *         already created before this call.
     */
    bool write_metadata(
        const std::string& stream_name,
        const std::unordered_map<std::string, std::string>& tags);

    /**
     * @brief Say when the samples of a stream were taken.
     *
     * Applies to the stream's positions and to each of its attributes. Must come
     * before the stream's first write() call. A write() past the end of an acyclic
     * list is refused.
     *
     * @param stream_name Stream the times belong to.
     * @param times       Time of sample i, in seconds.
     * @return False, changing nothing, when the stream already has a sample.
     */
    bool set_times(const std::string& stream_name, const Kinesis::TimeSampling& times);

    /** @brief The times set for a stream, or nullopt for one given none. */
    [[nodiscard]] std::optional<Kinesis::TimeSampling> times(const std::string& stream_name) const;

    /**
     * @brief Finalize and close the archive.
     *
     * Safe to call on an unopened or already-closed cache; both are no-ops.
     */
    void close();

    [[nodiscard]] std::string get_last_error() const { return m_last_error; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;

    mutable std::string m_last_error;

    void set_error(std::string msg) const { m_last_error = std::move(msg); }

    bool write_vertex_sample(const std::string& stream_name, const SpatialSample& sample);
    bool write_curves_sample(const std::string& stream_name, const SpatialSample& sample);
};

} // namespace MayaFlux::IO
