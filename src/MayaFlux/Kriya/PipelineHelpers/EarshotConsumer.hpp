#pragma once

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKTimeline.hpp"
#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Yantra/Data/DataIO.hpp"

/**
 * @file EarshotConsumer.hpp
 * @brief What Earshot can hand what it hears to, and how it says where it was heard.
 */

namespace MayaFlux::Kakshya {
class DynamicSoundStream;
}

namespace MayaFlux::Kriya {

/** @brief What a consumer without an input_type of its own is handed. */
using HeardDatum = Yantra::Datum<std::vector<Kakshya::DataVariant>>;

/**
 * @brief Facet of a delivery's Datum: one region per stretch it was heard from, in order.
 *
 * Frames count from the start of the Earshot for a cut of the source, and are
 * frames of the slice's stream for a cut over a slice. Stretches of a cut of the
 * source are exact to the sample. Those of a slice cut are whole blocks: every
 * frame its voice read for the blocks the delivery touches. Operations that pass
 * facets on carry it to their results.
 */
[[nodiscard]] MAYAFLUX_API const Facet<Kakshya::RegionGroup>& heard_regions();

/**
 * @brief The stream the heard_regions of a delivery index: the stream a slice cut
 *        reads, or else the cut's record, when it keeps one.
 *
 * A record is written on the capture side while you hold it.
 */
[[nodiscard]] MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::DynamicSoundStream>>& heard_from();

/**
 * @brief The forms a delivery can be given in.
 *
 * Each is over a stream holding exactly what was heard, which is also the datum's
 * container: the stream itself (ContainerIO), the whole of it as regions
 * (RegionGroupIO, RegionIO), or its samples in anything built from DataVariants.
 * The stream is shared by every consumer of the delivery, so write elsewhere.
 */
template <typename Input>
concept HeardAs = std::constructible_from<Input, std::vector<Kakshya::DataVariant>>
    || std::same_as<Input, Yantra::ContainerIO>
    || std::same_as<Input, Yantra::RegionGroupIO>
    || std::same_as<Input, Yantra::RegionIO>;

namespace detail {

    /** @brief The input a consumer takes, HeardDatum unless it names one. */
    template <typename C>
    struct HeardInput {
        using type = HeardDatum;
    };

    template <typename C>
        requires requires { typename C::input_type; }
    struct HeardInput<C> {
        using type = typename C::input_type;
    };

}

/** @brief What Earshot builds for a consumer: its input_type, or HeardDatum when it names none. */
template <typename C>
using heard_input_t = typename detail::HeardInput<C>::type;

/** @brief Consumer that runs in three calls and never waits, as IntervalExtractor does. */
template <typename C>
concept SubmittableConsumer = requires(C& c, const heard_input_t<C>& in) {
    { c.submit(in) } -> std::convertible_to<bool>;
    { c.ready() } -> std::convertible_to<bool>;
    { c.collect().has_value() } -> std::convertible_to<bool>;
};

/** @brief Compute context whose dispatch gives the point it completes at, as ShaderExecutionContext is. */
template <typename C>
concept DispatchableConsumer = !SubmittableConsumer<C> && requires(C& c, const heard_input_t<C>& in) {
    { c.dispatch_async(in) } -> std::convertible_to<Core::TimelinePoint>;
    c.collect_result();
};

/** @brief Has a blocking apply_operation, as every ComputeOperation does. */
template <typename C>
concept OperationConsumer = requires(C& c, const heard_input_t<C>& in) { c.apply_operation(in); };

/** @brief Has a blocking process, as ComputationPipeline and ComputationGrammar do. */
template <typename C>
concept ProcessingConsumer = requires(C& c, const heard_input_t<C>& in) { c.process(in); };

/** @brief Something with only a blocking call. */
template <typename C>
concept BlockingConsumer = !SubmittableConsumer<C> && !DispatchableConsumer<C>
    && (OperationConsumer<C> || ProcessingConsumer<C>);

/** @brief Something Earshot can hand what it hears to. Its input is built from one channel of samples. */
template <typename C>
concept EarshotConsumer = (SubmittableConsumer<C> || DispatchableConsumer<C> || BlockingConsumer<C>)
    && HeardAs<heard_input_t<C>>;

/** @brief A chain over a compute matrix's fluent executor, written as for ComputeMatrix::with_async. */
template <typename M, typename Chain>
concept HeardChain = requires(M& matrix, Chain& chain, const HeardDatum& in) { chain(matrix.with(in)); };

} // namespace MayaFlux::Kriya
