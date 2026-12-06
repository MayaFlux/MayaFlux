#include "VoicedWorkflowState.hpp"

namespace MayaFlux::Yantra::Voiced {

std::shared_ptr<AudioSource> VoicedWorkflow::State::apply_operation()
{
    const auto here = subject.active;
    const auto view = picks();
    if (!here || !view || view->picked().empty()) {
        return nullptr;
    }
    const auto names = view->picked();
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

    const auto fail = [&](const std::string& why) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: '{}': {}", here->name, why);
        view->say(why);
    };

    std::any answer;
    try {
        const std::shared_ptr<Kakshya::SignalSourceContainer> container = piece;
        answer = view->run(std::any(ContainerIO { std::shared_ptr<Kakshya::SignalSourceContainer>(piece), container }));
    } catch (const std::exception& e) {
        fail(e.what());
        return nullptr;
    }

    std::shared_ptr<AudioSource> made;
    std::vector<std::string> told;
    const std::string& what = names.back();
    for (bool once = true; once; once = false) {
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

        made = subject.splice(here, stretch, result, given.size(), what);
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
    return made;
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::apply_operation(const std::shared_ptr<Kakshya::RegionGroup>& over,
    const std::shared_ptr<Common::OperationsView>& view, bool each, bool in_place, bool overlap_add, uint32_t crossfade)
{
    const auto here = subject.active;
    if (!here || !view || view->picked().empty() || !over) {
        return nullptr;
    }
    const std::string what = view->picked().back();
    const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
    const bool first_only = view->takes_one_channel() && channels > 1;
    const auto fail = [&](const std::string& why) -> std::shared_ptr<AudioSource> {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: '{}': {}", here->name, why);
        view->say(why);
        return nullptr;
    };

    const auto regions = Common::readable(*here, *over, first_only ? 1U : channels);
    if (regions.empty()) {
        return fail("the group has no regions in this stream");
    }
    std::vector<Stretch> stretches;
    for (const auto& region : regions) {
        stretches.emplace_back(region.start_coordinates[0], region.end_coordinates[0] + 1);
    }

    std::vector<Kakshya::RegionGroup> runs;
    for (size_t i = 0; i < (each ? regions.size() : 1); ++i) {
        auto run = *over;
        run.regions = each ? std::vector<Kakshya::Region> { regions[i] } : regions;
        run.current_region_index = 0;
        run.active_indices.clear();
        runs.push_back(std::move(run));
    }

    const std::shared_ptr<Kakshya::SignalSourceContainer> container = here->stream;
    std::vector<std::any> answers;
    for (const auto& run : runs) {
        try {
            answers.push_back(view->run(std::any(RegionGroupIO { run, container })));
        } catch (const std::exception& e) {
            return fail(e.what());
        }
    }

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
            made = subject.place(here, Common::answered(*here, stretches, heard, each, what), in_place, crossfade, what, overlap_add);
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
        return made;
    }

    if (std::any_cast<RegionGroupIO>(&answers.front())) {
        auto found = std::make_shared<Kakshya::RegionGroup>(what);
        for (const auto& answer : answers) {
            const auto* group = std::any_cast<RegionGroupIO>(&answer);
            if (!group) {
                return fail(what + " answered regions for one region and something else for another");
            }
            std::ranges::copy_if(group->data.regions, std::back_inserter(found->regions), [](const Kakshya::Region& region) {
                return !region.start_coordinates.empty() && !region.end_coordinates.empty();
            });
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
