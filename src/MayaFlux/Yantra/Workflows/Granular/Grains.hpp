#pragma once

#include "ContourTransformer.hpp"
#include "GrainSorter.hpp"
#include "ScatterTransformer.hpp"

#include "MayaFlux/Transitive/Parallel/AsyncGroup.hpp"
#include "MayaFlux/Yantra/ComputeGrammar.hpp"
#include "MayaFlux/Yantra/Extractors/FeatureExtractor.hpp"
#include "MayaFlux/Yantra/Sorters/RegionKeySorter.hpp"

/**
 * @file Grains.hpp
 * @brief The way in to Granular: grains found, chosen, ordered and sounded, as one grammar.
 */

namespace MayaFlux::Kakshya {
class DynamicSoundStream;
class SoundFileContainer;
}

namespace MayaFlux::Yantra::Granular {

/**
 * @class Grains
 * @brief Builds a grammar of Granular's stages from a sound or from grains already cut, and runs it.
 *
 * Each call adds one stage, the operation it names with the settings given,
 * checked as it is added. From a sound the first stage cuts it into grains
 * (cut, windows); from grains it is left out. Then any number of stages choose
 * and order them (select, select_by, sort, order), and one stage sounds them
 * (contour, scatter, joined, spaced), after which nothing more is added. A
 * stage out of that order throws where it is added.
 *
 * grammar() is the same form OperationsView::grammar() gives back, each stage
 * pinned to its operation. found() runs the stages before the sounding one and
 * answers the grains with every record the stages left; to_stream() and
 * to_container() run them all, at the sound's rate. Every run builds its
 * operations anew, so one Grains may run on several threads at once.
 *
 * @code
 * auto rising = Granular::Grains(sound).windows(4800, 4800).select().joined().to_container();
 *
 * GrainSorterConfig walk;
 * walk.method = GrainOrder::SHUFFLE;
 * auto cloud = Granular::Grains(RegionGroupIO { pieces, stream }).order(walk).spaced(0.02).to_stream();
 * @endcode
 */
class Grains {
public:
    /** @brief Start from a sound, which the first stage cuts into grains. */
    MAYAFLUX_API explicit Grains(std::shared_ptr<Kakshya::SignalSourceContainer> sound);

    /** @brief Start from grains, with the sound they lie in on the datum. */
    MAYAFLUX_API explicit Grains(Datum<Kakshya::RegionGroup> grains);

    /**
     * @brief Cut the sound into grains by a FeatureExtractor method: windows, onset or quiet pieces, or any other.
     * @throws std::logic_error When it is not the first stage from a sound.
     * @throws std::invalid_argument For settings FeatureExtractor refuses.
     */
    MAYAFLUX_API Grains& cut(FeatureExtractorConfig config);

    /**
     * @brief Cut the sound into windows of size frames, one every hop frames.
     * @throws std::logic_error As cut() does.
     * @throws std::invalid_argument For a size or hop of 0, or a hop above the size.
     */
    MAYAFLUX_API Grains& windows(uint32_t size, uint32_t hop);

    /**
     * @brief Order, keep or gather the grains by values measured on their samples; by default RMS, quietest first.
     * @throws std::logic_error When there are no grains to choose from, or they are already sounded.
     * @throws std::invalid_argument For settings RegionSelector refuses.
     */
    MAYAFLUX_API Grains& select(RegionSelectorConfig config = {});

    /**
     * @brief Order the grains by the weighted sum of these measures, ascending, RegionSelector's ORDER.
     * @throws std::logic_error As select() does.
     * @throws std::invalid_argument For settings RegionSelector refuses.
     */
    MAYAFLUX_API Grains& select_by(std::vector<RegionMeasure> measures);

    /**
     * @brief Order the grains by values set on each of them, as RegionKeySorter reads them.
     * @throws std::logic_error As select() does.
     * @throws std::invalid_argument For keys RegionKeySorter refuses.
     */
    MAYAFLUX_API Grains& sort(RegionKeySorterConfig config);

    /**
     * @brief Put the grains in a sequence, with repeats and gaps, as GrainSorter makes it.
     * @throws std::logic_error As select() does.
     * @throws std::invalid_argument For settings GrainSorter refuses.
     */
    MAYAFLUX_API Grains& order(GrainSorterConfig config);

    /**
     * @brief Sound the grains by moving the sound's gestures to where their order puts them.
     * @throws std::logic_error As select() does.
     * @throws std::invalid_argument For settings ContourTransformer refuses.
     */
    MAYAFLUX_API Grains& contour(ContourTransformerConfig config);

    /**
     * @brief Sound the grains scattered through time and across outputs.
     * @throws std::logic_error As select() does.
     * @throws std::invalid_argument For settings ScatterTransformer refuses.
     */
    MAYAFLUX_API Grains& scatter(ScatterTransformerConfig config);

    /**
     * @brief Sound the grains end to end, each whole and unshaped.
     * @throws std::logic_error As select() does.
     */
    MAYAFLUX_API Grains& joined();

    /**
     * @brief Sound the grains end to end at the config's outputs and under its shape; its steps are replaced.
     * @throws std::logic_error As select() does.
     * @throws std::invalid_argument For settings ScatterTransformer refuses.
     */
    MAYAFLUX_API Grains& joined(ScatterTransformerConfig config);

    /**
     * @brief Sound the grains one every seconds, overlapping where they are longer, at the config's outputs and
     *        under its shape, Hann by default; its steps are replaced.
     * @throws std::logic_error As select() does.
     * @throws std::invalid_argument For seconds below 0 or not finite, or settings ScatterTransformer refuses.
     */
    MAYAFLUX_API Grains& spaced(double seconds, ScatterTransformerConfig config = {});

    /** @brief The stages as a grammar, each pinned to its operation; run it with the datum this Grains started from. */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<ComputationGrammar> grammar() const;

    /**
     * @brief The grains as the stages before the sounding one leave them, with the sound and every record.
     * @throws std::logic_error From a sound with no cut.
     * @throws std::runtime_error When a stage accepts nothing it is given or fails.
     */
    [[nodiscard]] MAYAFLUX_API Datum<Kakshya::RegionGroup> found() const;

    /**
     * @brief Every stage run, answered as a stream at the sound's rate.
     * @throws std::logic_error When nothing sounds the grains.
     * @throws std::runtime_error When a stage fails, or the grains lie in no sound.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::DynamicSoundStream> to_stream() const;

    /**
     * @brief Every stage run, answered as a sound file container at the sound's rate, as `| Audio` takes it.
     * @throws As to_stream().
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::SoundFileContainer> to_container() const;

    /**
     * @brief to_stream() on a thread of its own, the stream given to done on that thread.
     *
     * work keeps the run until it ends and receives what it throws. done is
     * not called for a run that throws.
     *
     * @throws std::logic_error At once, when nothing sounds the grains.
     */
    template <typename Done>
        requires std::invocable<Done&, std::shared_ptr<Kakshya::DynamicSoundStream>>
    void to_stream_async(const std::shared_ptr<Parallel::AsyncGroup<>>& work, Done done) const
    {
        require_sounded();
        work->submit(std::async(std::launch::async, [made = *this, done = std::move(done)]() mutable {
            done(made.to_stream());
        }));
    }

    /**
     * @brief to_container() on a thread of its own, the container given to done on that thread.
     *
     * As to_stream_async().
     *
     * @throws std::logic_error At once, when nothing sounds the grains.
     */
    template <typename Done>
        requires std::invocable<Done&, std::shared_ptr<Kakshya::SoundFileContainer>>
    void to_container_async(const std::shared_ptr<Parallel::AsyncGroup<>>& work, Done done) const
    {
        require_sounded();
        work->submit(std::async(std::launch::async, [made = *this, done = std::move(done)]() mutable {
            done(made.to_container());
        }));
    }

private:
    enum class Held : uint8_t {
        SOUND,
        GRAINS,
        SOUNDED
    };

    using Stage = std::function<void(ComputationGrammar::Builder&)>;

    Grains& add(Stage stage, Held needs, Held leaves);
    MAYAFLUX_API void require_sounded() const;
    [[nodiscard]] std::shared_ptr<ComputationGrammar> grammar_of(size_t count) const;
    [[nodiscard]] DataIO sounded() const;

    std::shared_ptr<Kakshya::SignalSourceContainer> m_sound;
    std::optional<Datum<Kakshya::RegionGroup>> m_grains;
    std::vector<Stage> m_stages;
    Held m_held { Held::SOUND };
};

} // namespace MayaFlux::Yantra::Granular
