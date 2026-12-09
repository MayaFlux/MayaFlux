#include "VoicedWorkflowState.hpp"

#include "MayaFlux/Kinesis/Discrete/Extract.hpp"

namespace MayaFlux::Yantra::Voiced {

namespace {

    /**
     * Grains an operation answered, in the frames of the source: each moved on by @p by, or, when the operation
     * was given samples joined from stretches, mapped back from the joined frames and split where they were
     * joined, each piece a span of the whole source that keeps the grain's own values.
     */
    std::vector<Kakshya::RegionSegment> placed_segments(const std::vector<Kakshya::RegionSegment>& answered, uint64_t by,
        const std::vector<std::pair<size_t, size_t>>* joined, const AudioSource& source)
    {
        std::vector<Kakshya::RegionSegment> out;
        const uint32_t channels = source.stream ? std::max(source.stream->get_num_channels(), 1U) : 1U;
        const auto whole = Kakshya::Region::audio_span(0, std::max<uint64_t>(source.length, 1) - 1, 0, channels - 1);
        for (const auto& segment : answered) {
            const auto covered = segment.covered();
            if (covered.start_coordinates.empty() || covered.end_coordinates.empty()) {
                continue;
            }
            if (!joined) {
                auto placed = segment;
                placed.source_region.start_coordinates[0] += by;
                placed.source_region.end_coordinates[0] += by;
                out.push_back(std::move(placed));
                continue;
            }
            const std::vector<std::pair<size_t, size_t>> inside {
                { covered.start_coordinates[0], covered.end_coordinates[0] + 1 }
            };
            for (const auto& [first, end] : Kinesis::Discrete::unjoin_intervals(inside, *joined)) {
                auto placed = segment;
                placed.source_region = whole;
                placed.offset_in_region = { first + by, 0 };
                placed.segment_size = { end - first, 0 };
                placed.clear_cache();
                out.push_back(std::move(placed));
            }
        }
        return out;
    }

}

std::optional<std::pair<std::shared_ptr<AudioSource>, std::shared_ptr<Common::OperationsView>>> VoicedWorkflow::State::still_there(
    const std::weak_ptr<AudioSource>& source, const std::weak_ptr<Common::OperationsView>& view, const std::string& what) const
{
    auto here = source.lock();
    auto shown = view.lock();
    if (closed || !shown) {
        return std::nullopt;
    }
    if (!here || !subject.holds(here)) {
        MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: the source {} ran on went away before it answered, the answer is dropped", what);
        shown->say(what + " answered for a source that went away");
        return std::nullopt;
    }
    return std::pair { std::move(here), std::move(shown) };
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::apply_operation(bool pressed)
{
    const auto here = subject.active;
    const auto view = picks();
    if (!here || !view || view->picked().empty()) {
        return nullptr;
    }
    const std::string what = view->picked().back();
    const Stretch stretch = here->selected.value_or(Stretch { 0, here->length });
    const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
    const auto rate = static_cast<uint32_t>(here->rate);
    const bool first_only = view->takes_one_channel() && channels > 1;

    std::vector<std::vector<double>> given = Common::channels_of(*here, stretch);
    if (first_only) {
        given.resize(1);
    }
    auto piece = std::make_shared<Kakshya::DynamicSoundStream>(rate, static_cast<uint32_t>(given.size()));
    piece->write_frames(std::vector<std::span<const double>>(given.begin(), given.end()), 0);
    const std::shared_ptr<Kakshya::SignalSourceContainer> container = piece;
    std::any input(ContainerIO { std::shared_ptr<Kakshya::SignalSourceContainer>(piece), container });

    if (pressed) {
        view->run_async({ std::move(input) },
            [weak = self, source = std::weak_ptr<AudioSource>(here), shown = std::weak_ptr<Common::OperationsView>(view),
                stretch, as_given = given.size(), first_only, what](std::vector<std::any> answers) {
                const auto state = weak.lock();
                if (!state) {
                    return;
                }
                if (const auto found = state->still_there(source, shown, what)) {
                    static_cast<void>(state->take_answer(found->first, found->second, answers.front(), stretch, as_given, first_only, what));
                }
            });
        return nullptr;
    }

    std::any answer;
    try {
        answer = view->run(input);
    } catch (const std::exception& e) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "VoicedWorkflow: '{}': {}", here->name, e.what());
        view->say(e.what());
        return nullptr;
    }
    return take_answer(here, view, answer, stretch, given.size(), first_only, what);
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::take_answer(const std::shared_ptr<AudioSource>& here,
    const std::shared_ptr<Common::OperationsView>& view, const std::any& answer, Stretch stretch, size_t as_given,
    bool first_only, const std::string& what)
{
    const auto fail = [&](const std::string& why) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: '{}': {}", here->name, why);
        view->say(why);
    };

    std::shared_ptr<AudioSource> made;
    std::vector<std::string> told;
    for (bool once = true; once; once = false) {
        if (const auto* found = std::any_cast<SegmentIO>(&answer)) {
            auto grains = std::make_shared<std::vector<Kakshya::RegionSegment>>(
                placed_segments(found->data, stretch.first, found->facets.get(Common::joined_from()), *here));
            told.push_back(std::format("{} found {} grains", what, grains->size()));
            if (!grains->empty()) {
                here->grains.emplace_back(what, std::move(grains));
            }
            redraw_active();
            continue;
        }
        if (const auto* found = std::any_cast<RegionGroupIO>(&answer)) {
            auto group = std::make_shared<Kakshya::RegionGroup>(found->data);
            std::erase_if(group->regions, [](const Kakshya::Region& region) {
                return region.start_coordinates.empty() || region.end_coordinates.empty();
            });
            for (auto& region : group->regions) {
                region.start_coordinates[0] += stretch.first;
                region.end_coordinates[0] += stretch.first;
            }
            if (group->name.empty()) {
                group->name = what;
            }
            told.push_back(std::format("{} found {} regions", what, group->regions.size()));
            if (!group->regions.empty()) {
                here->groups.push_back(std::move(group));
            }
            redraw_active();
            continue;
        }
        std::vector<std::vector<double>> result;
        if (const auto* data = std::any_cast<DataIO>(&answer)) {
            for (const auto& variant : data->data) {
                const auto values = Kakshya::convert_variant<double>(variant);
                result.emplace_back(values.begin(), values.end());
            }
        } else if (const auto* rows = std::any_cast<Datum<std::vector<std::vector<double>>>>(&answer)) {
            result = rows->data;
        } else {
            const bool numbers = std::any_cast<Datum<Eigen::MatrixXd>>(&answer) != nullptr;
            const bool records = std::any_cast<Datum<Kakshya::CompositeArray>>(&answer) != nullptr;
            told.push_back(what + (numbers ? " is plotted in operations" : records ? " gave records, see results" : " gave something with no way to show it yet"));
            continue;
        }
        if (std::ranges::all_of(result, [](const auto& channel) { return channel.empty(); })) {
            told.push_back(what + " found nothing");
            continue;
        }

        made = subject.splice(here, stretch, result, as_given, what);
        if (!made) {
            fail(what + " left nothing");
            continue;
        }
        told.push_back("added " + made->name);
    }
    std::string said = first_only ? "on channel 0 only" : "";
    for (const auto& line : told) {
        said += (said.empty() ? "" : ". ") + line;
    }
    if (!said.empty()) {
        view->say(said);
    }
    return replace_preview(made);
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::apply_operation(const std::shared_ptr<Kakshya::RegionGroup>& over,
    const std::shared_ptr<Common::OperationsView>& view, bool each, bool in_place, bool overlap_add, uint32_t crossfade, bool pressed)
{
    const auto here = subject.active;
    if (!here || !view || view->picked().empty() || !over) {
        return nullptr;
    }
    const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
    const bool first_only = view->takes_one_channel() && channels > 1;

    const auto regions = Common::readable(*here, *over, first_only ? 1U : channels);
    if (regions.empty()) {
        const std::string why = "the group has no regions in this stream";
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "VoicedWorkflow: '{}': {}", here->name, why);
        view->say(why);
        return nullptr;
    }
    std::vector<Stretch> stretches;
    for (const auto& region : regions) {
        stretches.emplace_back(region.start_coordinates[0], region.end_coordinates[0] + 1);
    }

    const std::shared_ptr<Kakshya::SignalSourceContainer> container = here->stream;
    std::vector<std::any> inputs;
    for (size_t i = 0; i < (each ? regions.size() : 1); ++i) {
        auto one = *over;
        one.regions = each ? std::vector<Kakshya::Region> { regions[i] } : regions;
        one.current_region_index = 0;
        one.active_indices.clear();
        inputs.emplace_back(RegionGroupIO { std::move(one), container });
    }
    return run_over(here, view, std::move(inputs), std::move(stretches), each, in_place, overlap_add, crossfade, pressed);
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::apply_operation(
    const std::shared_ptr<std::vector<Kakshya::RegionSegment>>& over, const std::shared_ptr<Common::OperationsView>& view,
    bool each, bool in_place, bool overlap_add, uint32_t crossfade, bool pressed)
{
    const auto here = subject.active;
    if (!here || !view || view->picked().empty() || !over) {
        return nullptr;
    }
    const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
    const bool first_only = view->takes_one_channel() && channels > 1;

    const auto grains = Common::readable(*here, *over, first_only ? 1U : channels);
    if (grains.empty()) {
        const std::string why = "the grains do not lie in this stream";
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "VoicedWorkflow: '{}': {}", here->name, why);
        view->say(why);
        return nullptr;
    }
    std::vector<Stretch> stretches;
    for (const auto& grain : grains) {
        const auto covered = grain.covered();
        stretches.emplace_back(covered.start_coordinates[0], covered.end_coordinates[0] + 1);
    }

    const std::shared_ptr<Kakshya::SignalSourceContainer> container = here->stream;
    std::vector<std::any> inputs;
    for (size_t i = 0; i < (each ? grains.size() : 1); ++i) {
        inputs.emplace_back(SegmentIO { each ? std::vector<Kakshya::RegionSegment> { grains[i] } : grains, container });
    }
    return run_over(here, view, std::move(inputs), std::move(stretches), each, in_place, overlap_add, crossfade, pressed);
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::run_over(const std::shared_ptr<AudioSource>& here,
    const std::shared_ptr<Common::OperationsView>& view, std::vector<std::any> inputs, std::vector<Stretch> stretches,
    bool each, bool in_place, bool overlap_add, uint32_t crossfade, bool pressed)
{
    const std::string what = view->picked().back();
    const auto fail = [&](const std::string& why) -> std::shared_ptr<AudioSource> {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: '{}': {}", here->name, why);
        view->say(why);
        return nullptr;
    };

    if (pressed) {
        view->run_async(std::move(inputs),
            [weak = self, source = std::weak_ptr<AudioSource>(here), shown = std::weak_ptr<Common::OperationsView>(view),
                stretches = std::move(stretches), each, in_place, overlap_add, crossfade, what](std::vector<std::any> answers) {
                const auto state = weak.lock();
                if (!state) {
                    return;
                }
                if (const auto found = state->still_there(source, shown, what)) {
                    static_cast<void>(state->take_answers(found->first, found->second, answers, stretches,
                        each, in_place, overlap_add, crossfade, what));
                }
            });
        return nullptr;
    }

    std::vector<std::any> answers;
    for (const auto& input : inputs) {
        try {
            answers.push_back(view->run(input));
        } catch (const std::exception& e) {
            return fail(e.what());
        }
    }
    return take_answers(here, view, answers, stretches, each, in_place, overlap_add, crossfade, what);
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::replace_preview(const std::shared_ptr<AudioSource>& made)
{
    if (!previewing || !made) {
        return made;
    }
    if (const auto old = preview_lane.lock(); old && old != made) {
        static_cast<void>(remove(old));
    }
    preview_lane = made;
    return made;
}

void VoicedWorkflow::State::toggle_preview()
{
    previewing = !previewing;
    if (!previewing) {
        preview_lane.reset();
    }
    if (const auto view = picks()) {
        view->set_actions(operation_actions());
    }
    if (const auto view = regions_picks()) {
        view->set_actions(region_actions());
    }
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::take_laid(const std::shared_ptr<AudioSource>& here,
    const Planar& channels, const std::vector<std::pair<std::pair<size_t, size_t>, std::pair<size_t, size_t>>>& laid,
    bool in_place, bool overlap_add, uint32_t crossfade, const std::string& what)
{
    if (channels.empty() || channels.front().size() < 2) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "VoicedWorkflow: '{}': {} left nothing", here->name, what);
        return nullptr;
    }
    const auto last_channel = static_cast<uint64_t>(channels.size() - 1);
    Kakshya::RegionGroup pieces(what);
    for (const auto& [in_answer, in_source] : laid) {
        if (in_answer.second <= in_answer.first || in_source.second <= in_source.first) {
            continue;
        }
        auto region = Kakshya::Region::audio_span(in_answer.first, in_answer.second - 1, 0, last_channel);
        region.set(Common::replaces(), std::pair<uint64_t, uint64_t> { in_source.first, in_source.second });
        pieces.add_region(std::move(region));
    }
    try {
        return subject.place(here, RegionGroupIO { std::move(pieces), Common::stream_of(channels, here->rate) },
            in_place, crossfade, what, overlap_add);
    } catch (const std::exception& e) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "VoicedWorkflow: '{}': {}", here->name, e.what());
        return nullptr;
    }
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::take_answers(const std::shared_ptr<AudioSource>& here,
    const std::shared_ptr<Common::OperationsView>& view, const std::vector<std::any>& answers,
    const std::vector<Stretch>& stretches, bool each, bool in_place, bool overlap_add, uint32_t crossfade, const std::string& what)
{
    const auto fail = [&](const std::string& why) -> std::shared_ptr<AudioSource> {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: '{}': {}", here->name, why);
        view->say(why);
        return nullptr;
    };

    const auto audio = [](const std::any& answer) -> std::optional<Planar> {
        if (const auto* data = std::any_cast<DataIO>(&answer)) {
            return Common::planar_of(*data);
        }
        if (const auto* rows = std::any_cast<Datum<Planar>>(&answer)) {
            return rows->data;
        }
        return std::nullopt;
    };

    std::shared_ptr<AudioSource> made;
    if (const auto* data = std::any_cast<DataIO>(&answers.front()); data && !each && answers.size() == 1) {
        if (const auto* laid = data->facets.get(laid_from())) {
            made = take_laid(here, Common::planar_of(*data), *laid, in_place, overlap_add, crossfade, what);
            view->say(made
                    ? std::format("added {}: {} frames of {} channels, {} pieces laid", made->name, made->length,
                          made->stream->get_num_channels(), laid->size())
                    : what + " was not placed, see the log");
            return replace_preview(made);
        }
    }
    if (audio(answers.front())) {
        std::vector<Planar> heard;
        for (const auto& answer : answers) {
            auto channels_given = audio(answer);
            if (!channels_given) {
                return fail(what + " answered channels for one region and something else for another");
            }
            heard.push_back(std::move(*channels_given));
        }
        if (std::ranges::any_of(heard, [](const Planar& one) {
                return std::ranges::all_of(one, [](const auto& channel) { return channel.empty(); });
            })) {
            return fail(what + " left nothing for a region");
        }
        try {
            made = subject.place(here, Common::answered(*here, stretches, heard, each, what), in_place, crossfade,
                what, overlap_add);
        } catch (const std::exception& e) {
            return fail(e.what());
        }
        uint64_t given = 0;
        for (const auto& stretch : stretches) {
            given += stretch.second - stretch.first;
        }
        uint64_t answered_frames = 0;
        for (const auto& one : heard) {
            answered_frames += one.empty() ? 0 : one.front().size();
        }
        view->say(made
                ? std::format("added {}: {} frames of {} channels, from {} regions of {} frames, {} answered",
                      made->name, made->length, made->stream->get_num_channels(), stretches.size(), given, answered_frames)
                : what + " was not placed, see the log");
        return replace_preview(made);
    }

    if (std::any_cast<SegmentIO>(&answers.front())) {
        auto grains = std::make_shared<std::vector<Kakshya::RegionSegment>>();
        for (const auto& answer : answers) {
            const auto* found = std::any_cast<SegmentIO>(&answer);
            if (!found) {
                return fail(what + " answered grains for one run and something else for another");
            }
            auto placed = placed_segments(found->data, 0, found->facets.get(Common::joined_from()), *here);
            grains->insert(grains->end(), std::make_move_iterator(placed.begin()), std::make_move_iterator(placed.end()));
        }
        view->say(std::format("{} found {} grains", what, grains->size()));
        if (!grains->empty()) {
            here->grains.emplace_back(what, std::move(grains));
            redraw_active();
        }
        return nullptr;
    }

    if (std::any_cast<RegionGroupIO>(&answers.front())) {
        auto found = std::make_shared<Kakshya::RegionGroup>(what);
        for (const auto& answer : answers) {
            const auto* group = std::any_cast<RegionGroupIO>(&answer);
            if (!group) {
                return fail(what + " answered regions for one region and something else for another");
            }
            const auto* joined = group->facets.get(Common::joined_from());
            for (const auto& region : group->data.regions) {
                if (region.start_coordinates.empty() || region.end_coordinates.empty()) {
                    continue;
                }
                if (!joined) {
                    found->regions.push_back(region);
                    continue;
                }
                const std::vector<std::pair<size_t, size_t>> inside {
                    { region.start_coordinates[0], region.end_coordinates[0] + 1 }
                };
                for (const auto& [first, end] : Kinesis::Discrete::unjoin_intervals(inside, *joined)) {
                    auto placed = region;
                    placed.start_coordinates[0] = first;
                    placed.end_coordinates[0] = end - 1;
                    found->regions.push_back(std::move(placed));
                }
            }
        }
        view->say(std::format("{} found {} regions", what, found->regions.size()));
        if (!found->regions.empty()) {
            here->groups.push_back(std::move(found));
            redraw_active();
        }
        return nullptr;
    }

    const auto& last = answers.back();
    const bool numbers = std::any_cast<Datum<Eigen::MatrixXd>>(&last) != nullptr;
    const bool records = std::any_cast<Datum<Kakshya::CompositeArray>>(&last) != nullptr;
    std::string said = what + (numbers ? " is plotted in operations" : records ? " gave records, see results" : " gave something with no way to show it yet");
    if (answers.size() > 1) {
        said += std::format(", for the last of {} regions", answers.size());
    }
    view->say(said);
    return nullptr;
}

} // namespace MayaFlux::Yantra::Voiced
