#pragma once

#include "AudioSource.hpp"
#include "SoundRender.hpp"

#include "MayaFlux/Yantra/Data/DataIO.hpp"
#include "MayaFlux/Yantra/Transformers/ConvolutionTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/MathematicalTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/SpectralTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/TemporalTransformer.hpp"

/**
 * @file AudioSourceUtils.hpp
 * @brief Channels of samples read from, written to and made out of AudioSources, and the regions that go with them.
 */

namespace MayaFlux::Yantra::Common {

/** @brief Samples by channel. */
using Planar = std::vector<std::vector<double>>;

/** @brief A file to write: its path, its channels and its rate. */
using RenderFile = std::tuple<std::string, Planar, double>;

/**
 * @brief The settings of one operation of an edit row, held as the transformer that runs them takes them.
 *
 * A row carries a list of these, run in order, so one row is one operation or a combination of several.
 * The row's region holds them as std::vector<EditConfig>.
 */
using EditConfig = std::variant<std::shared_ptr<SpectralTransformerConfig>, std::shared_ptr<TemporalTransformerConfig>,
    std::shared_ptr<MathematicalTransformerConfig>, std::shared_ptr<ConvolutionTransformerConfig>>;

/**
 * @brief On a region of an answer: the frames [first, end) of the source it was made from, which placing
 *        in place writes it over. A region without it can only be placed as a new lane.
 */
[[nodiscard]] MAYAFLUX_API const Facet<std::pair<uint64_t, uint64_t>>& replaces();

[[nodiscard]] MAYAFLUX_API std::vector<double> samples_of(const AudioSource& source, uint32_t channel);

/**
 * Pieces of regions laid in one signal: those whose regions overlap are summed where they lie, and the rest
 * follow one another with no gap. The parts are in the order of their starts. Gives the signal and where each
 * piece begins in it, each tapered by @p crossfade frames at both ends, none for 0.
 */
[[nodiscard]] MAYAFLUX_API std::pair<Planar, std::vector<uint64_t>> overlapped(
    const std::vector<std::pair<Stretch, const Planar*>>& parts, size_t channels, uint32_t crossfade);

/** What a render of the regions of a group makes, by the settings, each with the name it is to have. */
[[nodiscard]] MAYAFLUX_API std::vector<RenderFile> region_files(const AudioSource& source, const Kakshya::RegionGroup& group,
    const Common::SoundRenderConfig& config);

/**
 * What a render of lanes makes: each on its own, or all of them one after the other. Nothing, with the reason in
 * @p why, for lanes that cannot be joined because their channels or rates differ.
 */
[[nodiscard]] MAYAFLUX_API std::optional<std::vector<RenderFile>> lane_files(
    const std::vector<std::shared_ptr<AudioSource>>& lanes, const Common::SoundRenderConfig& config, std::string& why);

/** The channels with the pitch heard moved to the pitch drawn. */
[[nodiscard]] MAYAFLUX_API std::vector<std::vector<double>> pitch_moved(std::vector<std::vector<double>> out, const AudioSource& here);

/** The channels multiplied by the level drawn. */
[[nodiscard]] MAYAFLUX_API std::vector<std::vector<double>> level_applied(std::vector<std::vector<double>> out, const AudioSource& here);

/**
 * Each channel through every operation each region carries, in the order the row holds them. A selection gain
 * runs on the whole channel with the selection in its config, which is how it reaches past the stretch. Any
 * other operation runs on the stretch of samples alone and that stretch is replaced by what comes back, whatever
 * its length. The stretch of a spectral config is the one in the config, and of the others the region's.
 * A pitch synchronous operation with no contour follows the pitch heard in its stretch.
 */
[[nodiscard]] MAYAFLUX_API Planar edited(Planar out, const AudioSource& here, std::span<const Kakshya::Region> edits);

/** The settings of one operation of a transformer, by its class and value, ready for a region of the active source. */
[[nodiscard]] MAYAFLUX_API Common::EditConfig default_config(const std::pair<uint8_t, uint8_t>& code, const AudioSource& here,
    const Kakshya::Region& region);

/** A stretch of every channel of a source. */
[[nodiscard]] MAYAFLUX_API std::vector<std::vector<double>> channels_of(const AudioSource& source, const Stretch& stretch);

/** Copy a source's groups and grains to one made from it, without the regions or grains that reach a cut. What grains cached is dropped. */
MAYAFLUX_API void hand_over(const AudioSource& from, AudioSource& to, std::optional<uint64_t> cut);

/**
 * The colour the waveform gives the frames [from, to) of a source: red, green and blue for how much of their
 * spectrum lies below 250 Hz, between, and above 4 kHz, the strongest at full. A pale blue before the source is
 * measured.
 */
[[nodiscard]] MAYAFLUX_API glm::vec3 tint_of(const AudioSource& source, uint64_t from, uint64_t to);

/** The frames [first, end) a region covers in time, or nothing when it has none or lies past the end. */
[[nodiscard]] MAYAFLUX_API std::optional<Stretch> stretch_of(const Kakshya::Region& region, uint64_t length);

/** Frames a stream holds. */
[[nodiscard]] MAYAFLUX_API uint64_t frames_in(const Kakshya::DynamicSoundStream& stream);

/** Frames [first, end) of every channel of a stream. */
[[nodiscard]] MAYAFLUX_API Planar read_frames(const Kakshya::DynamicSoundStream& stream, const Stretch& stretch);

/** Every region of a group that lies in the source, each with the channels it covers, in the group's order. */
[[nodiscard]] MAYAFLUX_API std::vector<std::pair<Stretch, Planar>> given_of(const AudioSource& source, const Kakshya::RegionGroup& group);

/** The pieces one after the other. */
[[nodiscard]] MAYAFLUX_API Planar joined(const std::vector<std::pair<Stretch, Planar>>& pieces);

[[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::DynamicSoundStream> stream_of(const Planar& channels, double rate);

[[nodiscard]] MAYAFLUX_API Planar planar_of(const DataIO& answer);

/** What was answered for regions, as regions of a stream of the pieces joined. */
[[nodiscard]] MAYAFLUX_API RegionGroupIO answered(const AudioSource& from, const std::vector<Stretch>& over,
    const std::vector<Planar>& answers, bool each, const std::string& name);

/**
 * Copy the groups and grains of a source to one made from it by writing pieces over stretches, edits being
 * those stretches in order and the length each piece has. A region or grain after one moves by the difference,
 * one of exactly a stretch takes the piece's length, and any other that overlaps one is dropped. A grain carried
 * lies in the whole of the new stream, keeps its own values and drops what it cached.
 */
MAYAFLUX_API void carry_groups(const AudioSource& from, AudioSource& to, const std::vector<std::pair<Stretch, uint64_t>>& edits);

/**
 * The regions of a group that lie in the source, as the operations are given them: over the channels
 * asked for, with the facets they carry and the source's own frames whatever coordinates they came with.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Region> readable(const AudioSource& source, const Kakshya::RegionGroup& group, uint32_t channels);

/**
 * The grains that lie wholly in the source, as the operations are given them: over the channels asked for, each
 * keeping its span inside its source region and its own values. A grain reaching past the end is left out.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::RegionSegment> readable(const AudioSource& source, const std::vector<Kakshya::RegionSegment>& grains, uint32_t channels);

} // namespace MayaFlux::Yantra::Common
