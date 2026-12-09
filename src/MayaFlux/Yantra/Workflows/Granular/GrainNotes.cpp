#include "GrainNotes.hpp"

#include "ContourTransformer.hpp"
#include "GrainSorter.hpp"
#include "ScatterTransformer.hpp"

#include "MayaFlux/Yantra/Workflows/Common/View/ConfigView.hpp"

namespace MayaFlux::Yantra::Granular {

namespace {

    using Notes = std::vector<std::pair<const void*, std::string_view>>;

    template <auto Member>
    std::pair<const void*, std::string_view> noted(std::string_view text)
    {
        return { FacetMember<Member>::id(), text };
    }

    void annotate(AccessorTree& tree, const Notes& notes)
    {
        for (auto& value : tree.values) {
            const auto found = std::ranges::find(notes, value.key, &Notes::value_type::first);
            if (found != notes.end()) {
                value.facets.set(Common::ConfigNote { .text = std::string(found->second) });
            }
        }
        for (auto& below : tree.trees) {
            annotate(below, notes);
        }
    }

    const Notes& all_notes()
    {
        static const Notes notes {
            noted<&ScatterTransformerConfig::operation>("The one move made while there are no steps, with built-in values. Not read once a step is added."),
            noted<&ScatterTransformerConfig::outputs>("How many outputs the scatter makes; 0 is as many as the source has. Output n plays source channel n, wrapping round."),
            noted<&ScatterTransformerConfig::shape>("Each grain's envelope, as weights from its start to its end, before any SHAPED move. Heard in hear and render."),
            noted<&ScatterTransformerConfig::frame_size>("Samples in each spectral frame, 64 to 2048 in powers of two, or 0. With a size each grain is sounded as a run of spectral frames and grains laid over one another are averaged, not summed, so the level stays as it is however many overlap."),
            noted<&ScatterTransformerConfig::window_size>("Samples in each window when something here measures the grains."),
            noted<&ScatterTransformerConfig::hop_size>("Samples between those windows."),
            noted<&ScatterTransformerConfig::channel>("The source channel that measuring reads."),
            noted<&ScatterStep::quantity>("What this move changes: when each grain starts (SPACED), how far it slides to continue what came before (SPLICED), which outputs it sounds on (SPREAD), its echoes (TRAILED), or its envelope (SHAPED)."),
            noted<&ScatterStep::field>("A number from 0 to 1 for every grain, such as its place in the source or a random draw. The map turns it into this move's value."),
            noted<&ScatterStep::map>("How the field becomes the value. LINEAR and EXPONENTIAL run from low at 0 to high at 1. PALETTE picks one of values."),
            noted<&ScatterStep::values>("PALETTE: the values picked from. TURN: how many turns there are."),
            noted<&ScatterStep::low>("LINEAR and EXPONENTIAL: the value at field 0."),
            noted<&ScatterStep::high>("LINEAR and EXPONENTIAL: the value at field 1."),
            noted<&ScatterStep::draw>("DRAWN: how each grain's number is drawn."),
            noted<&ScatterStep::seed>("DRAWN: the seed, so the same seed repeats the draw."),
            noted<&ScatterStep::echoes>("TRAILED: how many echoes each grain gains."),
            noted<&ScatterStep::decay>("TRAILED: each echo's weight over the one before, 0 to 1."),

            noted<&RegionSelectorConfig::method>("What is done with the values measured: order the regions, keep those within ranges, take the nearest to targets, or group them in clusters."),
            noted<&RegionSelectorConfig::window_size>("Samples in each window a region is measured with. SPECTRAL needs a power of two up to 2048."),
            noted<&RegionSelectorConfig::hop_size>("Samples between those windows, at most the window."),
            noted<&RegionSelectorConfig::channel>("The channel of the container measured."),
            noted<&RegionSelectorConfig::clusters>("CLUSTER: clusters wanted; fewer are made when fewer regions differ."),
            noted<&RegionMeasure::by>("The analyzer the grains are measured by."),
            noted<&RegionMeasure::energy>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::statistics>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::spectral>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::waveform>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::weight>("How much this measure counts when several are mixed, above 0."),
            noted<&RegionMeasure::direction>("Ascending counts a higher value for, descending against."),
            noted<&RegionMeasure::low>("WITHIN: the least value kept, in the measure's own units."),
            noted<&RegionMeasure::high>("WITHIN: the greatest value kept."),
            noted<&RegionMeasure::target>("NEAREST: the value wanted, in the measure's own units."),

            noted<&ContourTransformerConfig::operation>("The one move made while there are no steps, with built-in values. Not read once a step is added."),
            noted<&ContourTransformerConfig::channel>("The channel measured; every channel is moved alike."),
            noted<&ContourStep::quantity>("How the sound is moved: PITCHED, DYNAMICS or PROJECTIONS."),
            noted<&ContourStep::amount>("0 leaves the sound, 1 matches the grains, above 1 goes past them, below 0 goes the other way."),
            noted<&ContourStep::window_size>("Samples in each window of the measures and moves."),
            noted<&ContourStep::hop_size>("Samples between those windows, at most the window."),
            noted<&ContourStep::candidates>("PITCHED and DYNAMICS: moves tried in each round of the search, an odd number."),
            noted<&ContourStep::pitched_move>("PITCHED: how the ratio is applied."),
            noted<&ContourStep::most_octaves>("PITCHED: the greatest move either way, in octaves."),
            noted<&ContourStep::most_share>("PERIODIC_SHARE: the greatest factor, either way, on the odds of a window's repeating energy against the rest."),
            noted<&ContourStep::pitch_weights>("PERIODS and PERIODIC_SHARE: the SwiftF0 weights the periods are heard with; empty hears them by autocorrelation."),
            noted<&ContourStep::low_frequency>("PERIODS and PERIODIC_SHARE by autocorrelation: the lowest repetition searched, in Hz."),
            noted<&ContourStep::high_frequency>("PERIODS and PERIODIC_SHARE by autocorrelation: the highest repetition searched, in Hz."),
            noted<&ContourStep::confidence_threshold>("PERIODS and PERIODIC_SHARE: the strength, or SwiftF0 confidence, below which a stretch has no period and keeps its own."),
            noted<&ContourStep::most_factor>("DYNAMICS: the greatest factor, its inverse the least, over all of the step's factors together."),
            noted<&ContourStep::most_curve>("DYNAMICS: the greatest exponent of the curve on magnitudes, its inverse the least."),
            noted<&ContourStep::rows>("PROJECTIONS: rows of window_size / 2 + 1 weights, row major; empty takes the spectral analyzer's total, first moment and one row per band."),
            noted<&ContourStep::band_edges>("PROJECTIONS with no rows: band edges as fractions of Nyquist."),
            noted<&ContourStep::as_ratios>("PROJECTIONS: rows after the first are matched as shares of the first, which is held, so each window keeps its own amount of it."),
            noted<&ContourStep::most_tilt>("PROJECTIONS: the greatest change a window takes, as relative entropy in nats from its own power spectrum."),

            noted<&GrainSorterConfig::method>("How the sequence of grains is made."),
            noted<&GrainSorterConfig::pattern>("WALK: the pattern the next grain is drawn by."),
            noted<&GrainSorterConfig::count>("WALK and LIKENESS: grains in the answer; 0 for as many as the group holds."),
            noted<&GrainSorterConfig::repeats>("REPEAT: times each grain comes, or the most when measures score it."),
            noted<&GrainSorterConfig::stride>("THIN: every stride-th grain is a candidate; 1 makes every grain one."),
            noted<&GrainSorterConfig::keep>("THIN: the probability each candidate is kept."),
            noted<&GrainSorterConfig::revisit>("LIKENESS: a grain may come again, though never twice in a row."),
            noted<&GrainSorterConfig::seed>("WALK, SHUFFLE and THIN: the seed of their draws, so a seed repeats a sequence."),
            noted<&GrainSorterConfig::window_size>("Samples in each window the grains are measured with."),
            noted<&GrainSorterConfig::hop_size>("Samples between those windows, at most the window."),
            noted<&GrainSorterConfig::channel>("The channel of the container measured."),

            noted<&GrainScatter::grain>("Each row's grain, by its number in the group given; an echo repeats its row's."),
            noted<&GrainScatter::start>("Each row's first frame in the answer."),
            noted<&GrainScatter::weight>("Each row's own weight; echoes fall by the decay."),
            noted<&GrainScatter::levels>("Each row's level on each output."),
            noted<&GrainScatter::shape>("Each row's envelope, as weights over its own length."),
            noted<&RegionSelection::score>("For each region of the answer, in its order: the sum ORDER sorted by, or the distance NEAREST did. Empty otherwise."),
            noted<&RegionSelection::cluster>("CLUSTER: the cluster of each region of the answer, numbered in the order the clusters first appear."),
        };
        return notes;
    }

} // namespace

void explain(AccessorTree& tree)
{
    annotate(tree, all_notes());
}

} // namespace MayaFlux::Yantra::Granular
