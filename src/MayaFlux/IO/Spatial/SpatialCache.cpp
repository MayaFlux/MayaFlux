#include "SpatialCache.hpp"

#include "AlembicShared.hpp"

#include "MayaFlux/IO/FileWriter.hpp"

#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

#include "MayaFlux/Journal/Archivist.hpp"


namespace MayaFlux::IO {

namespace {

    using namespace Alembic::AbcGeom;
    using Portal::Graphics::PrimitiveTopology;
    using alembic::GeomParamVariant;
    using alembic::set_attribute;
    using alembic::to_alembic_scope;

    /**
     * @brief True for a topology written through Alembic's Curves schema
     *        (grouped into curves via vertex_counts_per_curve). The
     *        remaining supported case, PrimitiveTopology::POINT_LIST, goes
     *        through the flat Points schema instead; every other topology
     *        is rejected by write().
     */
    bool uses_curve_schema(PrimitiveTopology topology)
    {
        return topology == PrimitiveTopology::LINE_LIST
            || topology == PrimitiveTopology::LINE_STRIP;
    }

    struct VertexStream {
        OPoints object;
        std::unordered_map<std::string, GeomParamVariant> geom_params;
    };

    struct CurvesStream {
        OCurves object;
        std::unordered_map<std::string, GeomParamVariant> geom_params;
    };

    Alembic::AbcCoreAbstract::TimeSamplingPtr to_alembic(const Kinesis::TimeSampling& times)
    {
        using Alembic::AbcCoreAbstract::TimeSampling;
        using Alembic::AbcCoreAbstract::TimeSamplingPtr;
        using Alembic::AbcCoreAbstract::TimeSamplingType;

        switch (times.kind()) {
        case Kinesis::TimeSampling::Kind::Cyclic:
            return TimeSamplingPtr(new TimeSampling(
                TimeSamplingType(static_cast<uint32_t>(times.stored_times().size()), times.time_per_cycle()),
                times.stored_times()));
        case Kinesis::TimeSampling::Kind::Acyclic:
            return TimeSamplingPtr(new TimeSampling(
                TimeSamplingType(TimeSamplingType::kAcyclic), times.stored_times()));
        default:
            return TimeSamplingPtr(new TimeSampling(times.step(), times.time(0).value_or(0.0)));
        }
    }

    /** @brief set_attribute(), with a new attribute timed as its stream is. */
    bool set_timed_attribute(
        std::unordered_map<std::string, GeomParamVariant>& params,
        const OCompoundProperty& arb_params,
        const Kakshya::SpatialAttribute& attribute,
        size_t expected_count,
        const std::optional<Kinesis::TimeSampling>& times)
    {
        const bool fresh = !params.contains(attribute.name);
        if (!set_attribute(params, arb_params, attribute.name, attribute.values,
                to_alembic_scope(attribute.scope), expected_count, attribute.name == "color")) {
            return false;
        }
        if (fresh && times) {
            std::visit([&times](auto& param) {
                if constexpr (requires { param.param; }) {
                    param.param.setTimeSampling(to_alembic(*times));
                } else {
                    param.setTimeSampling(to_alembic(*times));
                }
            },
                params.at(attribute.name));
        }
        return true;
    }

    size_t vertex_attribute_count(Kakshya::SpatialScope scope, size_t point_count)
    {
        return scope == Kakshya::SpatialScope::Constant || scope == Kakshya::SpatialScope::Uniform
            ? 1
            : point_count;
    }

    size_t curves_attribute_count(Kakshya::SpatialScope scope, size_t vertex_count, size_t curve_count)
    {
        switch (scope) {
        case Kakshya::SpatialScope::Constant:
            return 1;
        case Kakshya::SpatialScope::Uniform:
            return curve_count;
        case Kakshya::SpatialScope::Varying:
            return vertex_count;
        }
        return 1;
    }

} // namespace

struct SpatialCache::Impl {
    std::optional<OArchive> archive;
    std::unordered_map<std::string, std::unique_ptr<VertexStream>> vertex_streams;
    std::unordered_map<std::string, std::unique_ptr<CurvesStream>> curves_streams;
    std::unordered_map<std::string, MetaData> pending_metadata;
    std::unordered_map<std::string, Kinesis::TimeSampling> times;

    [[nodiscard]] std::optional<Kinesis::TimeSampling> times_of(const std::string& stream_name) const
    {
        const auto it = times.find(stream_name);
        return it != times.end() ? std::optional(it->second) : std::nullopt;
    }

    /**
     * @brief Guards the members above: write() and close() can run on
     *        different threads. In Impl rather than on SpatialCache
     *        directly so its defaulted move constructor still works.
     */
    std::mutex mutex;
};

SpatialCache::SpatialCache()
    : m_impl(std::make_unique<Impl>())
{
}

SpatialCache::~SpatialCache() = default;
SpatialCache::SpatialCache(SpatialCache&& other) noexcept
    : m_impl(std::move(other.m_impl))
    , m_last_error(std::move(other.m_last_error))
{
    other.m_impl = std::make_unique<Impl>();
}

SpatialCache& SpatialCache::operator=(SpatialCache&& other) noexcept
{
    if (this != &other) {
        m_impl = std::move(other.m_impl);
        m_last_error = std::move(other.m_last_error);
        other.m_impl = std::make_unique<Impl>();
    }
    return *this;
}

bool SpatialCache::open(const std::string& filepath)
{
    const auto resolved = resolve_write_path(filepath);

    try {
        m_impl->archive.emplace(Alembic::AbcCoreOgawa::WriteArchive(), resolved);
    } catch (const std::exception& e) {
        set_error(std::string("open: ") + e.what());
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "SpatialCache::open: failed for '{}': {}", resolved, e.what());
        return false;
    }

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "SpatialCache: opened '{}'", resolved);
    return true;
}

bool SpatialCache::write_vertex_sample(const std::string& stream_name, const SpatialSample& sample)
{
    const auto times = m_impl->times_of(stream_name);
    auto it = m_impl->vertex_streams.find(stream_name);
    if (it == m_impl->vertex_streams.end()) {
        MetaData md;
        auto mit = m_impl->pending_metadata.find(stream_name);
        if (mit != m_impl->pending_metadata.end()) {
            md = mit->second;
            m_impl->pending_metadata.erase(mit);
        }
        auto stream = std::make_unique<VertexStream>();
        stream->object = OPoints(m_impl->archive->getTop(), stream_name, md);
        if (times) {
            stream->object.getSchema().setTimeSampling(to_alembic(*times));
        }
        it = m_impl->vertex_streams.emplace(stream_name, std::move(stream)).first;
    }
    auto& stream = *it->second;
    auto& schema = stream.object.getSchema();

    const P3fArraySample pos_sample(
        reinterpret_cast<const V3f*>(sample.positions.data()), sample.positions.size());
    const V3fArraySample vel_sample = sample.velocities.empty()
        ? V3fArraySample()
        : V3fArraySample(reinterpret_cast<const V3f*>(sample.velocities.data()), sample.velocities.size());

    if (sample.ids.empty()) {
        schema.set(OPointsSchema::Sample(pos_sample, vel_sample));
    } else {
        const UInt64ArraySample id_sample(sample.ids.data(), sample.ids.size());
        schema.set(OPointsSchema::Sample(pos_sample, id_sample, vel_sample));
    }

    for (const auto& attr : sample.attributes) {
        const size_t expected = vertex_attribute_count(attr.scope, sample.positions.size());
        if (!set_timed_attribute(stream.geom_params, schema.getArbGeomParams(), attr, expected, times)) {
            set_error("write: attribute '" + attr.name + "' has an unsupported type, wrong "
                + "element count, or was redeclared with a different type");
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "SpatialCache::write: '{}': {}", stream_name, get_last_error());
            return false;
        }
    }

    return true;
}

bool SpatialCache::write_curves_sample(const std::string& stream_name, const SpatialSample& sample)
{
    const size_t expected_vertex_count = std::accumulate(
        sample.vertex_counts_per_curve.begin(), sample.vertex_counts_per_curve.end(), size_t { 0 },
        [](size_t acc, int32_t n) { return acc + static_cast<size_t>(n); });
    if (expected_vertex_count != sample.positions.size()) {
        set_error("write: vertex_counts_per_curve sum does not match positions.size()");
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "SpatialCache::write: '{}': {}", stream_name, get_last_error());
        return false;
    }

    const auto times = m_impl->times_of(stream_name);
    auto it = m_impl->curves_streams.find(stream_name);
    if (it == m_impl->curves_streams.end()) {
        MetaData md;
        auto mit = m_impl->pending_metadata.find(stream_name);
        if (mit != m_impl->pending_metadata.end()) {
            md = mit->second;
            m_impl->pending_metadata.erase(mit);
        }
        auto stream = std::make_unique<CurvesStream>();
        stream->object = OCurves(m_impl->archive->getTop(), stream_name, md);
        if (times) {
            stream->object.getSchema().setTimeSampling(to_alembic(*times));
        }
        it = m_impl->curves_streams.emplace(stream_name, std::move(stream)).first;
    }
    auto& stream = *it->second;
    auto& schema = stream.object.getSchema();

    const P3fArraySample pos_sample(
        reinterpret_cast<const V3f*>(sample.positions.data()), sample.positions.size());
    const Int32ArraySample nverts_sample(
        sample.vertex_counts_per_curve.data(), sample.vertex_counts_per_curve.size());

    schema.set(OCurvesSchema::Sample(pos_sample, nverts_sample, kLinear, kNonPeriodic));

    for (const auto& attr : sample.attributes) {
        const size_t expected = curves_attribute_count(
            attr.scope, sample.positions.size(), sample.vertex_counts_per_curve.size());
        if (!set_timed_attribute(stream.geom_params, schema.getArbGeomParams(), attr, expected, times)) {
            set_error("write: attribute '" + attr.name + "' has an unsupported type, wrong "
                + "element count, or was redeclared with a different type");
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "SpatialCache::write: '{}': {}", stream_name, get_last_error());
            return false;
        }
    }

    return true;
}

bool SpatialCache::write(const std::string& stream_name, const SpatialSample& sample)
{
    std::lock_guard lock(m_impl->mutex);

    if (!m_impl->archive) {
        set_error("write: archive not open");
        return false;
    }
    if (sample.positions.empty()) {
        set_error("write: no positions");
        return false;
    }
    if (const auto times = m_impl->times_of(stream_name)) {
        size_t written = 0;
        if (const auto points = m_impl->vertex_streams.find(stream_name); points != m_impl->vertex_streams.end()) {
            written = points->second->object.getSchema().getNumSamples();
        } else if (const auto curves = m_impl->curves_streams.find(stream_name); curves != m_impl->curves_streams.end()) {
            written = curves->second->object.getSchema().getNumSamples();
        }
        if (!times->time(written)) {
            set_error("write: the times of '" + stream_name + "' end before sample " + std::to_string(written));
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "SpatialCache::{}", get_last_error());
            return false;
        }
    }

    if (uses_curve_schema(sample.topology)) {
        if (!sample.ids.empty() || !sample.velocities.empty()) {
            set_error("write: ids/velocities must be empty for a curve topology");
            return false;
        }
        if (sample.vertex_counts_per_curve.empty()) {
            set_error("write: vertex_counts_per_curve is required for a curve topology");
            return false;
        }
        return write_curves_sample(stream_name, sample);
    }

    if (sample.topology == PrimitiveTopology::POINT_LIST) {
        if (!sample.vertex_counts_per_curve.empty()) {
            set_error("write: vertex_counts_per_curve must be empty for POINT_LIST");
            return false;
        }
        return write_vertex_sample(stream_name, sample);
    }

    set_error("write: unsupported topology; SpatialCache only writes "
              "POINT_LIST, LINE_LIST, LINE_STRIP");
    MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "{}", get_last_error());
    return false;
}

bool SpatialCache::write_metadata(
    const std::string& stream_name,
    const std::unordered_map<std::string, std::string>& tags)
{
    std::lock_guard lock(m_impl->mutex);

    if (m_impl->vertex_streams.contains(stream_name) || m_impl->curves_streams.contains(stream_name)) {
        set_error("write_metadata: stream '" + stream_name
            + "' already created; call write_metadata before its first write() call");
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "{}", get_last_error());
        return false;
    }

    auto& md = m_impl->pending_metadata[stream_name];
    for (const auto& [key, value] : tags) {
        md.set(key, value);
    }
    return true;
}

bool SpatialCache::set_times(const std::string& stream_name, const Kinesis::TimeSampling& times)
{
    std::lock_guard lock(m_impl->mutex);

    if (m_impl->vertex_streams.contains(stream_name) || m_impl->curves_streams.contains(stream_name)) {
        set_error("set_times: stream '" + stream_name + "' already has a sample");
        return false;
    }

    m_impl->times.insert_or_assign(stream_name, times);
    return true;
}

std::optional<Kinesis::TimeSampling> SpatialCache::times(const std::string& stream_name) const
{
    std::lock_guard lock(m_impl->mutex);
    return m_impl->times_of(stream_name);
}

void SpatialCache::close()
{
    std::lock_guard lock(m_impl->mutex);

    if (!m_impl->archive) {
        return;
    }

    m_impl->vertex_streams.clear();
    m_impl->curves_streams.clear();
    m_impl->pending_metadata.clear();
    m_impl->times.clear();
    m_impl->archive.reset();

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO, "SpatialCache: closed");
}

} // namespace MayaFlux::IO
