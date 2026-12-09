#include "VoicedWorkflowState.hpp"

namespace MayaFlux::Yantra::Voiced {

std::vector<Common::ConfigAction> VoicedWorkflow::State::operation_actions() const
{
    std::vector<Common::ConfigAction> out {
        { .name = "apply", .run = [weak = self] {
             if (const auto state = weak.lock(); state && !state->closed) {
                 static_cast<void>(state->apply_operation(true));
             }
         } },
        { .name = "preview", .run = [weak = self] {
             if (const auto state = weak.lock(); state && !state->closed) {
                 state->toggle_preview();
             }
         },
            .on = previewing },
    };
    for (size_t i = 0; i < options.views.size(); ++i) {
        out.push_back({ .name = options.views[i].first, .run = [weak = self, i] {
                           const auto state = weak.lock();
                           if (!state || state->closed || !state->subject.active || i >= state->options.views.size()) {
                               return;
                           }
                           state->options.views[i].second(state->subject.active,
                               [weak](std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name) {
                                   const auto held = weak.lock();
                                   if (!held || !stream) {
                                       return;
                                   }
                                   try {
                                       held->subject.take_in(held->subject.make_source(std::move(stream), std::move(name)));
                                   } catch (const std::exception& e) {
                                       held->say(e.what());
                                   }
                               });
                       } });
    }
    return out;
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::State::picks() const
{
    return operations_window ? operations_window->view() : column;
}

Common::OperationsView::Scope VoicedWorkflow::State::lane_scope() const
{
    return [weak = self]() -> std::pair<float, float> {
        const auto state = weak.lock();
        const auto here = state ? state->subject.active : nullptr;
        if (!here || !here->selected || here->length == 0) {
            return { 0.0F, 1.0F };
        }
        const auto whole = static_cast<double>(here->length);
        return { static_cast<float>(static_cast<double>(here->selected->first) / whole),
            static_cast<float>(static_cast<double>(here->selected->second) / whole) };
    };
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::State::open_operations()
{
    if (!surface) {
        return nullptr;
    }
    if (!surface->window()) {
        if (!column) {
            column = std::make_shared<Common::OperationsView>(*surface, options.operations, operation_actions(), options.explain);
            column->set_scope(lane_scope());
        }
        if (!std::exchange(column_shown, true)) {
            rechrome = true;
        }
        return column;
    }
    if (!operations_window || !operations_window->open()) {
        auto made = std::make_unique<Common::OperationsWindow>(options.operations, operation_actions(), "Operations", options.explain);
        made->view()->set_scope(lane_scope());
        if (operations_window) {
            made->view()->take_picks(*operations_window->view());
        }
        operations_window = std::move(made);
    }
    return operations_window->view();
}

void VoicedWorkflow::State::close_operations()
{
    if (std::exchange(column_shown, false)) {
        rechrome = true;
    }
    operations_window.reset();
}

std::shared_ptr<Common::AnalysisView> VoicedWorkflow::State::make_analysis_view()
{
    return std::make_shared<Common::AnalysisView>(*surface, subject.offered_measures(),
        [weak = self]() -> std::shared_ptr<AudioSource> {
            const auto state = weak.lock();
            return state ? state->subject.active : nullptr;
        },
        Common::AnalysisView::Events {
            .toggle = [weak = self](size_t index) {
                if (const auto state = weak.lock(); state && !state->closed) {
                    state->subject.toggle_measure(index);
                }
            },
            .close = [weak = self] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    state->show_analysis(false);
                }
            },
            .clear = [weak = self] {
                if (const auto state = weak.lock(); state && !state->closed && state->subject.active) {
                    state->subject.active->curves.clear();
                    state->redraw_active();
                }
            } });
}

void VoicedWorkflow::State::show_stack(bool shown)
{
    if (std::exchange(stack_shown, shown) != shown) {
        if (shown) {
            analysis_shown = false;
            regions_shown = false;
            edit_shown = false;
            render_shown = false;
        }
        rechrome = true;
    }
}

void VoicedWorkflow::State::show_analysis(bool shown)
{
    if (std::exchange(analysis_shown, shown) != shown) {
        if (shown) {
            stack_shown = false;
            regions_shown = false;
            edit_shown = false;
            render_shown = false;
        }
        rechrome = true;
    }
}

void VoicedWorkflow::State::render_chosen()
{
    const auto group = subject.active ? subject.active->chosen : nullptr;
    if (!group || group->regions.empty()) {
        say("choose a group under on");
        return;
    }
    static_cast<void>(subject.render_regions(group, *render_settings));
}

std::vector<std::string> VoicedWorkflow::State::render_picked_lanes()
{
    std::vector<std::shared_ptr<AudioSource>> picked;
    std::ranges::copy_if(subject.sources, std::back_inserter(picked), [](const auto& lane) { return lane->for_render; });
    if (picked.empty()) {
        say("tick the lanes to render under lanes");
        return {};
    }
    return subject.render_lanes(picked, *render_settings);
}

void VoicedWorkflow::State::record_now()
{
    if (recording) {
        stop_recording();
    } else if (render_settings->path.empty()) {
        say("set a path under render, then press record");
    } else {
        static_cast<void>(start_recording(*render_settings));
    }
}

bool VoicedWorkflow::State::start_recording(const Common::SoundRenderConfig& config)
{
    if (recording) {
        return false;
    }
    if (config.path.empty()) {
        say("set a path to record to");
        return false;
    }
    if (!options.io) {
        say("there is no IOManager to record with");
        return false;
    }
    const uint32_t id = options.io->capture_output(config.path, Common::write_options(config));
    if (id == 0) {
        say("the engine output could not be recorded");
        return false;
    }
    recording = id;
    recording_since = std::chrono::steady_clock::now();
    recording_seconds = config.seconds;
    recording_path = config.path;
    rechrome = true;
    if (render_window) {
        render_window->set_actions(render_actions());
    }
    say("recording to " + config.path);
    return true;
}

void VoicedWorkflow::State::stop_recording()
{
    if (!recording) {
        return;
    }
    const uint32_t id = *std::exchange(recording, std::nullopt);
    if (options.io) {
        options.io->stop_audio_capture(id);
    }
    rechrome = true;
    if (render_window && !closed) {
        render_window->set_actions(render_actions());
    }
    if (closed) {
        note = "recorded " + recording_path;
    } else {
        say("recorded " + recording_path);
    }
}

std::string VoicedWorkflow::State::render_signature() const
{
    std::string out;
    for (const auto& lane : subject.sources) {
        out += "|" + lane->name;
    }
    return out;
}

AccessorTree VoicedWorkflow::State::render_tree()
{
    const auto field = [config = render_settings]<typename T>(std::string name, T Common::SoundRenderConfig::* member) {
        return Accessor::make<T>(
            [config, member]() -> std::optional<T> { return config.get()->*member; },
            [config, member](const T& value) { config.get()->*member = value; },
            std::move(name));
    };

    AccessorTree tree;
    tree.name = "render";
    tree.add(Accessor::make<std::string>(
        [weak = self]() -> std::optional<std::string> {
            const auto state = weak.lock();
            return state ? state->note : std::string {};
        },
        nullptr, "status"));
    tree.add(field("path", &Common::SoundRenderConfig::path));
    tree.add(field("separate", &Common::SoundRenderConfig::separate));

    auto codec = Accessor::make<std::string>(
        [config = render_settings]() -> std::optional<std::string> {
            return config->codec_id == AV_CODEC_ID_NONE ? std::string("from path") : std::string(avcodec_get_name(config->codec_id));
        },
        [config = render_settings](const std::string& name) {
            const AVCodecDescriptor* found = avcodec_descriptor_get_by_name(name.c_str());
            config->codec_id = found ? found->id : AV_CODEC_ID_NONE;
        },
        "codec");

    AccessorTree file { .name = "file" };
    file.add(std::move(codec));
    file.add(field("bit_depth", &Common::SoundRenderConfig::bit_depth));
    file.add(field("bit_rate", &Common::SoundRenderConfig::bit_rate));
    tree.trees.push_back(std::move(file));

    const auto tagged = [config = render_settings](std::string key) {
        const auto find = [](IO::ContainerTags& tags, const std::string& of) {
            return std::ranges::find(tags.entries, of, &std::pair<std::string, std::string>::first);
        };
        return Accessor::make<std::string>(
            [config, key, find]() -> std::optional<std::string> {
                const auto at = find(config->tags, key);
                return at == config->tags.entries.end() ? std::string {} : at->second;
            },
            [config, key, find](const std::string& value) {
                const auto at = find(config->tags, key);
                if (at != config->tags.entries.end()) {
                    value.empty() ? static_cast<void>(config->tags.entries.erase(at)) : static_cast<void>(at->second = value);
                } else if (!value.empty()) {
                    config->tags.entries.emplace_back(key, value);
                }
            },
            key);
    };
    AccessorTree tags { .name = "tags" };
    for (const char* key : { "title", "artist", "album", "genre", "date", "comment", "copyright", "encoded_by" }) {
        tags.add(tagged(key));
    }
    tree.trees.push_back(std::move(tags));

    AccessorTree shaping { .name = "shaping" };
    shaping.add(field("loop_count", &Common::SoundRenderConfig::loop_count));
    shaping.add(field("normalize", &Common::SoundRenderConfig::normalize));
    shaping.add(field("peak_db", &Common::SoundRenderConfig::peak_db));
    shaping.add(field("fade_in", &Common::SoundRenderConfig::fade_in));
    shaping.add(field("fade_out", &Common::SoundRenderConfig::fade_out));
    shaping.add(field("tail", &Common::SoundRenderConfig::tail));
    tree.trees.push_back(std::move(shaping));

    AccessorTree regions { .name = "regions" };
    regions.add(Accessor::make<std::string>(
        [weak = self]() -> std::optional<std::string> {
            const auto state = weak.lock();
            const auto group = state && state->subject.active ? state->subject.active->chosen : nullptr;
            return group ? (group->name.empty() ? std::string("group") : group->name) : std::string("none chosen, see on in the regions pane");
        },
        nullptr, "group"));
    regions.add(field("overlap_add", &Common::SoundRenderConfig::overlap_add));
    regions.add(field("crossfade", &Common::SoundRenderConfig::crossfade));
    tree.trees.push_back(std::move(regions));

    AccessorTree lanes { .name = "lanes" };
    std::vector<std::string> named;
    for (const auto& lane : subject.sources) {
        std::string name = lane->name;
        for (size_t again = 2; std::ranges::find(named, name) != named.end(); ++again) {
            name = std::format("{} {}", lane->name, again);
        }
        named.push_back(name);
        lanes.add(Accessor::make<bool>(
            [weak = std::weak_ptr<AudioSource>(lane)]() -> std::optional<bool> {
                const auto held = weak.lock();
                return held ? std::optional<bool>(held->for_render) : std::nullopt;
            },
            [weak = std::weak_ptr<AudioSource>(lane)](const bool& on) {
                if (const auto held = weak.lock()) {
                    held->for_render = on;
                }
            },
            name));
    }
    tree.trees.push_back(std::move(lanes));

    AccessorTree record { .name = "recording" };
    record.add(field("seconds", &Common::SoundRenderConfig::seconds));
    tree.trees.push_back(std::move(record));

    render_laid = render_signature();
    return tree;
}

std::shared_ptr<Common::ConfigView> VoicedWorkflow::State::make_render_view()
{
    return std::make_shared<Common::ConfigView>(*surface, render_tree());
}

std::vector<Common::ConfigAction> VoicedWorkflow::State::render_actions()
{
    const auto act = [weak = self](void (*run)(State&)) {
        return [weak, run] {
            if (const auto state = weak.lock(); state && !state->closed) {
                run(*state);
            }
        };
    };
    return {
        { .name = "render regions", .run = act([](State& state) { state.render_chosen(); }) },
        { .name = "render lanes", .run = act([](State& state) { static_cast<void>(state.render_picked_lanes()); }) },
        { .name = "render taps", .run = act([](State& state) { static_cast<void>(state.subject.render_taps(*state.render_settings)); }) },
        { .name = recording ? "stop" : "record", .run = act([](State& state) { state.record_now(); }) },
    };
}

bool VoicedWorkflow::State::render_open() const
{
    return render_shown || (render_window && render_window->open());
}

void VoicedWorkflow::State::show_render(bool shown)
{
    if (surface && surface->window()) {
        if (!shown) {
            render_window.reset();
        } else if (!render_window || !render_window->open() || render_signature() != render_laid) {
            render_window = std::make_unique<Common::ConfigWindow>(render_tree(), render_actions(), "Render");
        }
        return;
    }
    if (std::exchange(render_shown, shown) != shown) {
        if (shown) {
            stack_shown = false;
            analysis_shown = false;
            regions_shown = false;
            edit_shown = false;
        }
        rechrome = true;
    }
}

void VoicedWorkflow::State::show_edit(bool shown)
{
    if (std::exchange(edit_shown, shown) != shown) {
        if (shown) {
            stack_shown = false;
            analysis_shown = false;
            regions_shown = false;
            render_shown = false;
        }
        rechrome = true;
    }
}

std::shared_ptr<Common::AnalysisView> VoicedWorkflow::State::make_edit_view()
{
    const auto with = [weak = self](auto act) {
        return [weak, act](auto... given) {
            if (const auto state = weak.lock(); state && !state->closed) {
                act(*state, given...);
            }
        };
    };
    return std::make_shared<Common::AnalysisView>(*surface, edit_offers().first,
        [weak = self]() -> std::shared_ptr<AudioSource> {
            const auto state = weak.lock();
            return state ? state->subject.active : nullptr;
        },
        Common::AnalysisView::Events {
            .toggle = with([](State& state, size_t index) { state.toggle_pick(index); }),
            .close = with([](State& state) { state.show_edit(false); }),
            .add = with([](State& state) { static_cast<void>(state.add_picked()); }),
            .clear = with([](State& state) { state.edit_picks.clear(); }) },
        "edit",
        [weak = self](size_t index) {
            const auto state = weak.lock();
            return state && std::ranges::find(state->edit_picks, index) != state->edit_picks.end();
        });
}

void VoicedWorkflow::State::toggle_pick(size_t index)
{
    if (const auto found = std::ranges::find(edit_picks, index); found != edit_picks.end()) {
        edit_picks.erase(found);
    } else if (index < edit_offers().second.size()) {
        edit_picks.push_back(index);
    }
}

bool VoicedWorkflow::State::add_picked()
{
    const auto here = subject.active;
    const auto region = subject.selection_region();
    if (!here || !region || edit_picks.empty()) {
        return false;
    }
    std::vector<Common::EditConfig> configs;
    for (const size_t pick : edit_picks) {
        configs.push_back(Common::default_config(edit_offers().second[pick], *here, *region));
    }
    edit_picks.clear();
    if (!subject.add_edit(*region, std::move(configs))) {
        return false;
    }
    new_row = here->stack.size() - 1;
    show_stack(true);
    return true;
}

void VoicedWorkflow::State::show_regions(bool shown)
{
    if (std::exchange(regions_shown, shown) != shown) {
        if (shown) {
            stack_shown = false;
            analysis_shown = false;
            edit_shown = false;
            render_shown = false;
        }
        rechrome = true;
    }
}

std::vector<std::shared_ptr<Kakshya::RegionGroup>> VoicedWorkflow::State::runnable() const
{
    std::vector<std::shared_ptr<Kakshya::RegionGroup>> out;
    if (subject.active) {
        std::ranges::copy_if(subject.active->groups, std::back_inserter(out),
            [this](const auto& group) { return group != subject.active->queued; });
    }
    return out;
}

std::string VoicedWorkflow::State::regions_signature() const
{
    std::string out = std::format("{}", static_cast<const void*>(subject.active.get()));
    for (const auto& group : runnable()) {
        out += std::format("|{}", group->name);
    }
    if (subject.active) {
        for (const auto& [lane, list] : subject.active->grains) {
            out += std::format("|{}@{}", lane, static_cast<const void*>(list.get()));
        }
    }
    return out;
}

Accessor VoicedWorkflow::State::choose_group(std::string name)
{
    auto choices = std::make_shared<Choices>();
    choices->groups = runnable();
    if (subject.active) {
        for (const auto& [lane, list] : subject.active->grains) {
            if (list) {
                choices->grain_lists.push_back(list);
                choices->grain_names.push_back(lane.empty() ? std::string("grains") : lane);
            }
        }
    }
    choices->names.emplace_back("none");
    for (const auto& group : choices->groups) {
        choices->names.push_back(group->name.empty() ? std::string("group") : group->name);
    }
    for (const auto& lane : choices->grain_names) {
        choices->names.push_back(lane);
    }
    for (size_t i = 0; i < choices->names.size(); ++i) {
        choices->views.emplace_back(choices->names[i]);
        choices->values.push_back(static_cast<double>(i));
    }

    auto on = Accessor::make<uint32_t>(
        [weak = self, choices]() -> std::optional<uint32_t> {
            const auto state = weak.lock();
            if (!state) {
                return std::nullopt;
            }
            const auto here = state->subject.active;
            const auto target = here ? here->chosen : nullptr;
            const auto found = std::ranges::find(choices->groups, target);
            if (target && found != choices->groups.end()) {
                return static_cast<uint32_t>(found - choices->groups.begin()) + 1U;
            }
            const auto grains = here ? here->chosen_grains : nullptr;
            const auto list = std::ranges::find(choices->grain_lists, grains);
            return grains && list != choices->grain_lists.end()
                ? static_cast<uint32_t>(choices->groups.size() + static_cast<size_t>(list - choices->grain_lists.begin())) + 1U
                : 0U;
        },
        [weak = self, choices](const uint32_t& index) {
            if (const auto state = weak.lock(); state && state->subject.active) {
                const auto here = state->subject.active;
                const size_t groups = choices->groups.size();
                here->chosen = index >= 1 && index <= groups ? choices->groups[index - 1] : std::shared_ptr<Kakshya::RegionGroup> {};
                here->chosen_grains = index > groups && index <= groups + choices->grain_lists.size()
                    ? choices->grain_lists[index - groups - 1]
                    : std::shared_ptr<std::vector<Kakshya::RegionSegment>> {};
            }
        },
        std::move(name));
    on.facets.set(ControlType { .id = typeid(uint32_t), .number = false, .enumeration = true, .combines = false,
        .names = choices->views, .values = choices->values });
    return on;
}

std::shared_ptr<Common::ConfigView> VoicedWorkflow::State::make_regions_view()
{
    AccessorTree tree;
    tree.name = "run";
    tree.add(choose_group("on"));

    const auto field = [weak = self]<typename T>(std::string name, T State::* member) {
        return Accessor::make<T>(
            [weak, member]() -> std::optional<T> {
                const auto state = weak.lock();
                return state ? std::optional<T>(state.get()->*member) : std::nullopt;
            },
            [weak, member](const T& value) {
                if (const auto state = weak.lock()) {
                    state.get()->*member = value;
                }
            },
            std::move(name));
    };
    tree.add(field("each", &State::run_each));
    tree.add(field("in_place", &State::run_in_place));
    tree.add(field("overlap_add", &State::run_overlap_add));
    tree.add(field("crossfade", &State::run_crossfade));

    return std::make_shared<Common::ConfigView>(*surface, std::move(tree));
}

std::vector<Common::ConfigAction> VoicedWorkflow::State::region_actions()
{
    return { { .name = "apply", .run = [weak = self] {
                  if (const auto state = weak.lock(); state && !state->closed) {
                      static_cast<void>(state->apply_regions(true));
                  }
              } },
        { .name = "preview", .run = [weak = self] {
             if (const auto state = weak.lock(); state && !state->closed) {
                 state->toggle_preview();
             }
         },
            .on = previewing } };
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::State::regions_picks() const
{
    return regions_operations_window ? regions_operations_window->view() : regions_operations;
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::State::open_regions_operations()
{
    if (!surface) {
        return nullptr;
    }
    if (!surface->window()) {
        if (!regions_operations) {
            regions_operations = std::make_shared<Common::OperationsView>(*surface, options.operations, region_actions(), options.explain);
        }
        show_regions_operations(!regions_operations_shown);
        return regions_operations;
    }
    if (!regions_operations_window || !regions_operations_window->open()) {
        auto made = std::make_unique<Common::OperationsWindow>(options.operations, region_actions(), "Operations on regions", options.explain);
        if (regions_operations_window) {
            made->view()->take_picks(*regions_operations_window->view());
        }
        regions_operations_window = std::move(made);
    }
    return regions_operations_window->view();
}

void VoicedWorkflow::State::show_regions_operations(bool shown)
{
    if (std::exchange(regions_operations_shown, shown) != shown) {
        rechrome = true;
    }
}

std::shared_ptr<AudioSource> VoicedWorkflow::State::apply_regions(bool pressed)
{
    const auto view = regions_picks();
    const auto group = subject.active ? subject.active->chosen : nullptr;
    const auto grains = subject.active ? subject.active->chosen_grains : nullptr;
    if (!view || view->picked().empty()) {
        return nullptr;
    }
    if (grains && !group) {
        if (grains->empty()) {
            view->say("the list of grains chosen under on is empty");
            return nullptr;
        }
        return apply_operation(grains, view, run_each, run_in_place, run_overlap_add, run_crossfade, pressed);
    }
    if (!group || group->regions.empty()) {
        view->say("choose a group or a list of grains under on");
        return nullptr;
    }
    return apply_operation(group, view, run_each, run_in_place, run_overlap_add, run_crossfade, pressed);
}

std::shared_ptr<Common::StackView> VoicedWorkflow::State::make_stack_view()
{
    const auto with = [weak = self](auto act) {
        return [weak, act](auto... given) {
            if (const auto state = weak.lock(); state && !state->closed) {
                act(*state, given...);
            }
        };
    };
    return std::make_shared<Common::StackView>(*surface,
        [weak = self]() -> std::shared_ptr<AudioSource> {
            const auto state = weak.lock();
            return state ? state->subject.active : nullptr;
        },
        Common::StackView::Events {
            .to_here = with([](State& state, size_t row) { static_cast<void>(state.subject.apply(row + 1)); }),
            .apply_all = with([](State& state) { static_cast<void>(state.subject.apply()); }),
            .clear = with([](State& state) { state.subject.revert(); }),
            .remove = with([](State& state, size_t row) { state.subject.remove_row(row); }),
            .enable = with([](State& state, size_t row, bool on) { state.subject.enable_row(row, on); }),
            .close = with([](State& state) { state.show_stack(false); }),
            .edit = with([](State& state) { state.show_edit(true); }),
        });
}

} // namespace MayaFlux::Yantra::Voiced
