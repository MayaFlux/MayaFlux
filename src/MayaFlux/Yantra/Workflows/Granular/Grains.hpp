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

namespace detail {
    /** @throws std::invalid_argument When there is no sound. */
    MAYAFLUX_API void check_sound(const std::shared_ptr<Kakshya::SignalSourceContainer>& sound);

    /** @brief Throws std::logic_error saying why a stage cannot be added or an ending cannot run. */
    [[noreturn]] MAYAFLUX_API void stage_out_of_order(std::string_view what);

    /** @throws std::invalid_argument For a size or hop of 0, or a hop above the size. */
    [[nodiscard]] MAYAFLUX_API FeatureExtractorConfig windows_of(uint32_t size, uint32_t hop);

    /** @brief The config with one SPLICED step within nothing in place of its steps. */
    [[nodiscard]] MAYAFLUX_API ScatterTransformerConfig joined_in(ScatterTransformerConfig config);

    /** @throws std::invalid_argument For seconds below 0 or not finite. */
    [[nodiscard]] MAYAFLUX_API ScatterTransformerConfig spaced_in(double seconds, ScatterTransformerConfig config);

    /** @throws std::runtime_error When the sound is not one, so there is no rate to answer at. */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::DynamicSoundStream> stream_of_answer(const DataIO& answer,
        const std::shared_ptr<Kakshya::SignalSourceContainer>& sound);

    /** @throws std::runtime_error As stream_of_answer does. */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::SoundFileContainer> container_of_answer(const DataIO& answer,
        const std::shared_ptr<Kakshya::SignalSourceContainer>& sound);
}

namespace Forms {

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
     * Grains are regions of a group (Grains) or segments of a source region
     * (SegmentGrains); every stage is the form of its operation for that carrier,
     * and a segment's own values and cache travel with it through each one. From a
     * sound, SegmentGrains cuts segments of one region spanning the whole sound.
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
     * auto cloud = Granular::SegmentGrains(SegmentIO { phrases, stream }).order(walk).spaced(0.02).to_stream();
     * @endcode
     */
    template <RegionCarrier Carrier>
    class Grains {
    public:
        /**
         * @brief Start from a sound, which the first stage cuts into grains.
         * @throws std::invalid_argument When there is no sound.
         */
        explicit Grains(std::shared_ptr<Kakshya::SignalSourceContainer> sound)
            : m_sound(std::move(sound))
        {
            detail::check_sound(m_sound);
        }

        /** @brief Start from grains, with the sound they lie in on the datum. */
        explicit Grains(Datum<Carrier> grains)
            : m_sound(grains.get_container())
            , m_grains(std::move(grains))
            , m_held(Held::GRAINS)
        {
        }

        /**
         * @brief Cut the sound into grains by a FeatureExtractor method: windows, onset or quiet pieces, or any other.
         * @throws std::logic_error When it is not the first stage from a sound.
         * @throws std::invalid_argument For settings FeatureExtractor refuses.
         */
        Grains& cut(FeatureExtractorConfig config)
        {
            const ComputationSignature by { static_cast<ExtractionMethod>(config.method) };
            return add(stage_of<FeatureExtractor<std::shared_ptr<Kakshya::SignalSourceContainer>, Carrier>>(by, std::move(config)),
                Held::SOUND, Held::GRAINS);
        }

        /**
         * @brief Cut the sound into windows of size frames, one every hop frames.
         * @throws std::logic_error As cut() does.
         * @throws std::invalid_argument For a size or hop of 0, or a hop above the size.
         */
        Grains& windows(uint32_t size, uint32_t hop)
        {
            return cut(detail::windows_of(size, hop));
        }

        /**
         * @brief Order, keep or gather the grains by values measured on their samples; by default RMS, quietest first.
         * @throws std::logic_error When there are no grains to choose from, or they are already sounded.
         * @throws std::invalid_argument For settings RegionSelector refuses.
         */
        Grains& select(RegionSelectorConfig config = {})
        {
            const ComputationSignature by { static_cast<SelectionMethod>(config.method) };
            return add(stage_of<Yantra::Forms::RegionSelector<Carrier>>(by, std::move(config)), Held::GRAINS, Held::GRAINS);
        }

        /**
         * @brief Order the grains by the weighted sum of these measures, ascending, RegionSelector's ORDER.
         * @throws std::logic_error As select() does.
         * @throws std::invalid_argument For settings RegionSelector refuses.
         */
        Grains& select_by(std::vector<RegionMeasure> measures)
        {
            RegionSelectorConfig config;
            config.measures = std::move(measures);
            return select(std::move(config));
        }

        /**
         * @brief Order the grains by values set on each of them, as RegionKeySorter reads them.
         * @throws std::logic_error As select() does.
         * @throws std::invalid_argument For keys RegionKeySorter refuses.
         */
        Grains& sort(RegionKeySorterConfig config)
        {
            const ComputationSignature by { SortingType::ALGORITHMIC };
            return add(stage_of<Yantra::Forms::RegionKeySorter<Carrier>>(by, std::move(config)), Held::GRAINS, Held::GRAINS);
        }

        /**
         * @brief Put the grains in a sequence, with repeats and gaps, as GrainSorter makes it.
         * @throws std::logic_error As select() does.
         * @throws std::invalid_argument For settings GrainSorter refuses.
         */
        Grains& order(GrainSorterConfig config)
        {
            const ComputationSignature by { static_cast<GrainOrder>(config.method) };
            return add(stage_of<Forms::GrainSorter<Carrier>>(by, std::move(config)), Held::GRAINS, Held::GRAINS);
        }

        /**
         * @brief Sound the grains by moving the sound's gestures to where their order puts them.
         * @throws std::logic_error As select() does.
         * @throws std::invalid_argument For settings ContourTransformer refuses.
         */
        Grains& contour(ContourTransformerConfig config)
        {
            const ComputationSignature by { static_cast<ContourQuantity>(config.operation) };
            return add(stage_of<Forms::ContourTransformer<Carrier>>(by, std::move(config)), Held::GRAINS, Held::SOUNDED);
        }

        /**
         * @brief Sound the grains scattered through time and across outputs.
         * @throws std::logic_error As select() does.
         * @throws std::invalid_argument For settings ScatterTransformer refuses.
         */
        Grains& scatter(ScatterTransformerConfig config)
        {
            const ComputationSignature by { static_cast<ScatterQuantity>(config.operation) };
            return add(stage_of<Forms::ScatterTransformer<Carrier>>(by, std::move(config)), Held::GRAINS, Held::SOUNDED);
        }

        /**
         * @brief Sound the grains end to end, each whole and unshaped.
         * @throws std::logic_error As select() does.
         */
        Grains& joined()
        {
            ScatterTransformerConfig config;
            config.shape = { 1.0 };
            return joined(std::move(config));
        }

        /**
         * @brief Sound the grains end to end at the config's outputs and under its shape; its steps are replaced.
         * @throws std::logic_error As select() does.
         * @throws std::invalid_argument For settings ScatterTransformer refuses.
         */
        Grains& joined(ScatterTransformerConfig config)
        {
            return scatter(detail::joined_in(std::move(config)));
        }

        /**
         * @brief Sound the grains one every seconds, overlapping where they are longer, at the config's outputs and
         *        under its shape, Hann by default; its steps are replaced.
         * @throws std::logic_error As select() does.
         * @throws std::invalid_argument For seconds below 0 or not finite, or settings ScatterTransformer refuses.
         */
        Grains& spaced(double seconds, ScatterTransformerConfig config = {})
        {
            return scatter(detail::spaced_in(seconds, std::move(config)));
        }

        /** @brief The stages as a grammar, each pinned to its operation; run it with the datum this Grains started from. */
        [[nodiscard]] std::shared_ptr<ComputationGrammar> grammar() const
        {
            return grammar_of(m_stages.size());
        }

        /**
         * @brief The grains as the stages before the sounding one leave them, with the sound and every record.
         * @throws std::logic_error From a sound with no cut.
         * @throws std::runtime_error When a stage accepts nothing it is given or fails.
         */
        [[nodiscard]] Datum<Carrier> found() const
        {
            if (m_held == Held::SOUND) {
                detail::stage_out_of_order("the sound is not cut into grains; cut or windows comes first");
            }
            const auto made = grammar_of(m_stages.size() - (m_held == Held::SOUNDED ? 1 : 0));
            return run<Carrier>(*made);
        }

        /**
         * @brief Every stage run, answered as a stream at the sound's rate.
         * @throws std::logic_error When nothing sounds the grains.
         * @throws std::runtime_error When a stage fails, or the grains lie in no sound.
         */
        [[nodiscard]] std::shared_ptr<Kakshya::DynamicSoundStream> to_stream() const
        {
            return detail::stream_of_answer(sounded(), m_sound);
        }

        /**
         * @brief Every stage run, answered as a sound file container at the sound's rate, as `| Audio` takes it.
         * @throws As to_stream().
         */
        [[nodiscard]] std::shared_ptr<Kakshya::SoundFileContainer> to_container() const
        {
            return detail::container_of_answer(sounded(), m_sound);
        }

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

        template <typename Op, typename Config>
        static Stage stage_of(ComputationSignature signature, Config config)
        {
            [[maybe_unused]] const Op checked { config };
            return [signature = std::move(signature), config = std::move(config)](ComputationGrammar::Builder& builder) {
                builder.rule(signature).uses(std::make_shared<Op>(config));
            };
        }

        Grains& add(Stage stage, Held needs, Held leaves)
        {
            if (m_held != needs) {
                if (m_held == Held::SOUNDED) {
                    detail::stage_out_of_order("the grains are already sounded; nothing follows the stage that sounds them");
                }
                if (m_held == Held::SOUND) {
                    detail::stage_out_of_order("the sound is not cut into grains; cut or windows comes first");
                }
                detail::stage_out_of_order("the grains are already cut; cut and windows only start from a sound");
            }
            m_stages.push_back(std::move(stage));
            m_held = leaves;
            return *this;
        }

        void require_sounded() const
        {
            if (m_held != Held::SOUNDED) {
                detail::stage_out_of_order("nothing sounds the grains; contour, scatter, joined or spaced comes last");
            }
        }

        [[nodiscard]] std::shared_ptr<ComputationGrammar> grammar_of(size_t count) const
        {
            ComputationGrammar::Builder builder(std::make_shared<const OperationRegistry>());
            for (size_t i = 0; i < count; ++i) {
                m_stages[i](builder);
            }
            return builder.build();
        }

        template <ComputeData Output>
        [[nodiscard]] Datum<Output> run(const ComputationGrammar& made) const
        {
            if (m_grains) {
                return made.process<Output>(*m_grains, made.signature());
            }
            return made.process<Output>(ContainerIO { m_sound }, made.signature());
        }

        [[nodiscard]] DataIO sounded() const
        {
            require_sounded();
            return run<std::vector<Kakshya::DataVariant>>(*grammar());
        }

        std::shared_ptr<Kakshya::SignalSourceContainer> m_sound;
        std::optional<Datum<Carrier>> m_grains;
        std::vector<Stage> m_stages;
        Held m_held { Held::SOUND };
    };

}

/** @brief The way in for grains that are regions of a group. */
using Grains = Forms::Grains<Kakshya::RegionGroup>;

/** @brief The way in for grains that are segments of a source region, each carrying its own values and cache. */
using SegmentGrains = Forms::Grains<std::vector<Kakshya::RegionSegment>>;

} // namespace MayaFlux::Yantra::Granular
