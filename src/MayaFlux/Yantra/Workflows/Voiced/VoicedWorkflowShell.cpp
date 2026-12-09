#include "VoicedWorkflowState.hpp"

namespace MayaFlux::Yantra::Voiced {

std::shared_ptr<AudioPlayer> VoicedWorkflow::State::view_of(const std::shared_ptr<AudioSource>& source) const
{
    for (const auto& one : views) {
        if (one->source() == source) {
            return one;
        }
    }
    return nullptr;
}

bool VoicedWorkflow::State::editing_active() const
{
    return subject.active && subject.active->editing;
}

bool VoicedWorkflow::State::remove(const std::shared_ptr<AudioSource>& source)
{
    static_cast<void>(subject.adopt());
    const auto found = std::ranges::find(subject.sources, source);
    if (found == subject.sources.end()) {
        return false;
    }
    const std::shared_ptr<AudioSource> gone = *found;
    const auto at = static_cast<size_t>(found - subject.sources.begin());

    if (subject.scrubbed.lock() == gone) {
        subject.end_scrub();
    }
    gone->stop_audition();
    gone->stop_taps();
    gone->map_windows.clear();
    std::erase_if(captures, [&gone](const auto& one) { return one.first.lock() == gone; });

    subject.sources.erase(found);
    if (subject.active == gone) {
        records_window.reset();
        subject.active = subject.sources.empty() ? nullptr : subject.sources[std::min(at, subject.sources.size() - 1)];
    }
    first_shown = std::min(first_shown, subject.sources.empty() ? 0 : subject.sources.size() - 1);

    if (surface) {
        removed.push_back(gone);
        rearrange = true;
    } else {
        gone->release();
    }
    return true;
}

void VoicedWorkflow::State::release_removed()
{
    for (const auto& source : removed) {
        source->release();
    }
    removed.clear();
}

Kinesis::AABB2D VoicedWorkflow::State::toolbar_box(float from, float to) const
{
    const float top = 1.0F - metrics.margin.y;
    return { .min = { from, top - metrics.row }, .max = { to, top } };
}

void VoicedWorkflow::State::button(const Kinesis::AABB2D& box, const std::string& name, std::function<void(State&)> act,
    const glm::vec4& color)
{
    View::button(*surface, metrics, toolbar_ids, box, name, [weak = self, act = std::move(act)] {
        if (const auto state = weak.lock(); state && !state->closed) {
            act(*state);
        } }, color);
}

void VoicedWorkflow::State::show_plot(size_t plot, bool shown_now)
{
    if (plot < plots.size() && plots[plot] != shown_now) {
        plots[plot] = shown_now;
        rechrome = true;
    }
}

void VoicedWorkflow::State::build_toolbar()
{
    surface->destroy(toolbar_ids);
    float at = -1.0F + metrics.margin.x;
    Portal::Text::load_icon_font();
    const auto icon = [this, &at](Portal::Text::Icon which, std::span<const glm::vec2> shape, void (*act)(State&)) {
        const auto text = Portal::Text::icon(which);
        const float wide = text ? metrics.width_of(*text) : 1.6F * metrics.row * metrics.pixel.x / metrics.pixel.y;
        const auto box = toolbar_box(at, at + wide);
        if (text) {
            button(box, *text, act);
        } else {
            button(box, "", act);
            View::glyph(*surface, toolbar_ids, box, shape);
        }
        at += wide + metrics.gap.x;
    };
    icon(Portal::Text::Icon::Play, Common::k_play_shape, [](State& state) { state.subject.play(); });
    icon(Portal::Text::Icon::Stop, Common::k_stop_shape, [](State& state) { state.subject.stop_all(); });
    icon(Portal::Text::Icon::ChevronUp, Common::k_up_shape, [](State& state) { state.scroll(-1); });
    icon(Portal::Text::Icon::ChevronDown, Common::k_down_shape, [](State& state) { state.scroll(1); });

    toolbar_parts.clear();
    unmarking = marked_now();
    editable = selection_editable();
    actionable = has_actions();
    focusable = zoomed();
    marking = markable();
    if (!actionable && menu_open == Menu::Actions) {
        menu_open = Menu::None;
    }
    using Act = void (*)(State&);
    const auto tool = [this, &at](const std::string& name, const std::string& caption, Act act, const glm::vec4& color) {
        const auto box = toolbar_box(at, at + metrics.width_of(caption));
        button(box, caption, act, color);
        toolbar_parts.add(name, box);
        at = box.max.x + metrics.gap.x;
    };
    const glm::vec4 plain = Common::palette().control;
    const glm::vec4 lit = Common::palette().chosen_edge;

    tool("+", "+", [](State& state) { static_cast<void>(state.capture({})); }, plain);
    tool("-", "-", [](State& state) { static_cast<void>(state.remove(state.subject.active)); }, plain);
    if (marking) {
        const std::string mark_name = unmarking ? "Unmark" : "Mark";
        tool(mark_name, mark_name, [](State& state) {
            if (state.marked_now()) {
                state.subject.erase();
            } else {
                state.subject.mark();
            } }, plain);
    }

    tool("Render", "Render", [](State& state) { state.show_render(!state.render_open()); }, render_open() || recording ? lit : plain);

    if (editor_tools) {
        if (focusable) {
            tool("Focus", "Focus", [](State& state) { static_cast<void>(state.focus()); }, plain);
        }
        if (editable) {
            tool("Edit", "Edit", [](State& state) { state.show_edit(!state.edit_shown); }, edit_shown ? lit : plain);
        }

        at += metrics.gap.x;
        menu_left[0] = at;
        tool("Plots", "Plots " + Portal::Text::icon_or(menu_open == Menu::Plots ? Portal::Text::Icon::ChevronUp : Portal::Text::Icon::ChevronDown, menu_open == Menu::Plots ? "^" : "v"), [](State& state) {
            state.menu_open = state.menu_open == Menu::Plots ? Menu::None : Menu::Plots;
            state.rechrome = true; }, menu_open == Menu::Plots ? lit : plain);
        if (actionable) {
            menu_left[1] = at;
            tool("Actions", "Actions " + Portal::Text::icon_or(menu_open == Menu::Actions ? Portal::Text::Icon::ChevronUp : Portal::Text::Icon::ChevronDown, menu_open == Menu::Actions ? "^" : "v"), [](State& state) {
                state.menu_open = state.menu_open == Menu::Actions ? Menu::None : Menu::Actions;
                state.rechrome = true; }, menu_open == Menu::Actions ? lit : plain);
        }

        at += metrics.gap.x;
        tool("operations", "operations", [](State& state) {
            if (state.column_shown) {
                state.close_operations();
            } else {
                static_cast<void>(state.open_operations());
            } }, column_shown ? lit : plain);
        at -= metrics.gap.x;
    }

    status_left = at + metrics.gap.x;
    status = View::label(*surface, metrics, toolbar_ids, toolbar_box(status_left, 1.0F - metrics.margin.x), " ");
}

void VoicedWorkflow::State::chrome()
{
    if (column) {
        column->clear();
    }
    if (stack_view) {
        stack_view->clear();
    }
    if (analysis_view) {
        analysis_view->clear();
    }
    if (edit_view) {
        edit_view->clear();
    }
    if (render_view) {
        render_view->clear();
        render_view.reset();
    }
    if (regions_view) {
        regions_view->clear();
        regions_view.reset();
    }
    if (regions_operations) {
        regions_operations->clear();
    }
    surface->destroy(fixed);
    built_extent = surface->extent();
    editor_tools = editing_active();
    metrics = View::Metrics::of(*surface);
    const float beside = editor_tools && (column_shown || stack_shown || analysis_shown || regions_shown || edit_shown || render_shown)
        ? std::min(panel_pixels * metrics.pixel.x, 0.95F) + metrics.gap.x
        : 0.0F;
    edge = 1.0F - metrics.margin.x - beside;

    const auto& look = Common::palette();
    fixed.push_back(Forma::Pastelle::ground(*surface,
        Forma::Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));

    build_toolbar();
    if (editor_tools && analysis_shown && !stack_shown && !column_shown) {
        if (!analysis_view) {
            analysis_view = make_analysis_view();
        }
        const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
        analysis_view->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
            .max = { 1.0F - metrics.margin.x, highest } });
    }
    if (editor_tools && render_shown && !column_shown) {
        render_view = make_render_view();
        const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
        const Kinesis::AABB2D box { .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
            .max = { 1.0F - metrics.margin.x, highest } };
        const float below = pane_heading(box, "render",
            { { recording ? "stop" : "record", [](State& state) { state.record_now(); } },
                { "lanes", [](State& state) { static_cast<void>(state.render_picked_lanes()); } },
                { "regions", [](State& state) { state.render_chosen(); } } },
            [](State& state) { state.show_render(false); });
        render_view->build({ .min = box.min, .max = { box.max.x, below } });
    }
    if (editor_tools && edit_shown && !column_shown) {
        if (!edit_view) {
            edit_view = make_edit_view();
        }
        const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
        edit_view->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
            .max = { 1.0F - metrics.margin.x, highest } });
    }
    if (editor_tools && stack_shown && !column_shown) {
        if (!stack_view) {
            stack_view = make_stack_view();
        }
        const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
        if (new_row) {
            stack_view->select(*std::exchange(new_row, std::nullopt));
        }
        stack_view->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
            .max = { 1.0F - metrics.margin.x, highest } });
    }
    if (editor_tools && regions_shown && !column_shown) {
        regions_view = make_regions_view();
        regions_laid = regions_signature();
        const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
        const Kinesis::AABB2D box { .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
            .max = { 1.0F - metrics.margin.x, highest } };
        const float step = metrics.row + metrics.gap.y;
        View::dress(*surface, fixed,
            { .min = { box.min.x - metrics.pad.x, box.min.y - metrics.pad.y }, .max = { box.max.x + metrics.pad.x, box.max.y + metrics.pad.y } },
            look.ground, 6.0F);
        const std::string cross = Portal::Text::icon_or(Portal::Text::Icon::Close, "x");
        const float square = metrics.width_of(cross);
        const float picker = metrics.width_of("operations");
        const Kinesis::AABB2D close_box { .min = { box.max.x - square, box.max.y - metrics.row }, .max = box.max };
        const Kinesis::AABB2D picker_box { .min = { close_box.min.x - metrics.gap.x - picker, box.max.y - metrics.row },
            .max = { close_box.min.x - metrics.gap.x, box.max.y } };
        const float renderer = metrics.width_of("render");
        const Kinesis::AABB2D render_box { .min = { picker_box.min.x - metrics.gap.x - renderer, box.max.y - metrics.row },
            .max = { picker_box.min.x - metrics.gap.x, box.max.y } };
        View::label(*surface, metrics, fixed,
            { .min = { box.min.x, box.max.y - metrics.row }, .max = { render_box.min.x - metrics.gap.x, box.max.y } }, "regions", look.heading);
        View::button(*surface, metrics, fixed, render_box, "render", [weak = self] {
            if (const auto state = weak.lock(); state && !state->closed) {
                state->show_render(true);
            }
        });
        const bool picking = regions_operations_shown || (regions_operations_window && regions_operations_window->open());
        View::button(*surface, metrics, fixed, picker_box, "operations", [weak = self] {
            if (const auto state = weak.lock(); state && !state->closed) {
                static_cast<void>(state->open_regions_operations());
            }
        },
            picking ? look.chosen_edge : look.control);
        View::button(*surface, metrics, fixed, close_box, cross, [weak = self] {
            if (const auto state = weak.lock(); state && !state->closed) {
                state->show_regions(false);
            }
        });
        const float below = box.max.y - step;
        if (regions_operations_shown && regions_operations) {
            const float split = std::max(box.min.y, below - 6.0F * step);
            regions_view->build({ .min = { box.min.x, split }, .max = { box.max.x, below } });
            regions_operations->build({ .min = box.min, .max = { box.max.x, std::max(box.min.y, split - step) } });
        } else {
            regions_view->build({ .min = box.min, .max = { box.max.x, below } });
        }
    }
    if (editor_tools && (column_shown || stack_shown || analysis_shown || regions_shown || edit_shown || render_shown)) {
        const float grab = 4.0F * metrics.pixel.x;
        surface->drag_strip(panel_divider,
            { .min = { edge - grab, -1.0F + metrics.margin.y },
                .max = { edge + grab, toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y } },
            [weak = self](glm::vec2 at) {
                if (const auto state = weak.lock(); state && !state->closed) {
                    state->resize_panel(at.x);
                }
            });
    } else if (panel_divider) {
        surface->layer().set_visible(*panel_divider, false);
    }
    if (editor_tools && column_shown && column) {
        const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
        column->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
            .max = { 1.0F - metrics.margin.x, highest } });
    }
}

std::vector<VoicedWorkflow::State::MenuRow> VoicedWorkflow::State::menu_rows(Menu which) const
{
    std::vector<MenuRow> rows;
    if (which == Menu::Plots) {
        for (size_t plot = 0; plot < plots.size(); ++plot) {
            rows.push_back({ .label = std::string(k_plot_names[plot]),
                .checked = plots[plot],
                .act = [plot](State& state) { state.show_plot(plot, !state.plots[plot]); },
                .closes = false });
        }
        rows.push_back({ .label = "analysis", .checked = analysis_shown,
            .act = [](State& state) { state.show_analysis(!state.analysis_shown); }, .closes = true });
    } else if (which == Menu::Actions) {
        rows.push_back({ .label = "Stack", .checked = stack_shown,
            .act = [](State& state) { state.show_stack(!state.stack_shown); }, .closes = true });
        rows.push_back({ .label = "Regions", .checked = regions_shown,
            .act = [](State& state) { state.show_regions(!state.regions_shown); }, .closes = true });
        rows.push_back({ .label = "Apply", .checked = std::nullopt,
            .act = [](State& state) { static_cast<void>(state.subject.apply()); }, .closes = true });
        rows.push_back({ .label = "Revert", .checked = std::nullopt,
            .act = [](State& state) { state.subject.revert(); }, .closes = true });
    }
    return rows;
}

void VoicedWorkflow::State::drop_menu()
{
    surface->destroy(menu_ids);
    menu_parts.clear();
}

void VoicedWorkflow::State::close_menu()
{
    if (std::exchange(menu_open, Menu::None) != Menu::None) {
        rechrome = true;
    }
}

bool VoicedWorkflow::State::selection_editable() const
{
    return subject.active && (subject.active->selected || subject.active->band);
}

bool VoicedWorkflow::State::has_actions() const
{
    const auto& here = subject.active;
    return here
        && (here->selected || here->band || here->level.drawn || here->target.drawn || (here->marked && !here->marked->regions.empty()));
}

bool VoicedWorkflow::State::markable() const
{
    return subject.active && subject.active->selected;
}

bool VoicedWorkflow::State::zoomed() const
{
    const auto& here = subject.active;
    return here && here->view.second > here->view.first && (here->view.first != 0 || here->view.second < here->length);
}

bool VoicedWorkflow::State::marked_now() const
{
    const auto here = subject.active;
    if (!here || !here->taken || !here->selected || here->taken->second >= here->taken->first->regions.size()) {
        return false;
    }
    const auto& region = here->taken->first->regions[here->taken->second];
    return !region.start_coordinates.empty() && region.start_coordinates[0] == here->selected->first
        && region.end_coordinates[0] + 1 == here->selected->second;
}

void VoicedWorkflow::State::build_menu()
{
    drop_menu();
    if (menu_open == Menu::None || !editor_tools) {
        return;
    }
    const auto rows = menu_rows(menu_open);
    float wide = 0.0F;
    for (const auto& row : rows) {
        wide = std::max(wide, metrics.width_of(row.label));
    }
    const float left = std::clamp(menu_left[menu_open == Menu::Plots ? 0 : 1], -1.0F + metrics.margin.x,
        1.0F - metrics.margin.x - wide);
    const float step = metrics.row + metrics.gap.y;
    const float top = toolbar_box(0.0F, 0.0F).min.y - metrics.gap.y;

    View::dress(*surface, menu_ids,
        { .min = { left - metrics.pad.x, top - step * static_cast<float>(rows.size()) - metrics.pad.y + metrics.gap.y },
            .max = { left + wide + metrics.pad.x, top + metrics.pad.y } },
        Common::palette().ground, 6.0F);
    float at = top;
    for (const auto& row : rows) {
        const Kinesis::AABB2D box { .min = { left, at - metrics.row }, .max = { left + wide, at } };
        View::button(*surface, metrics, menu_ids, box, row.label,
            [weak = self, act = row.act, closes = row.closes] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    act(*state);
                    if (closes) {
                        state->menu_open = Menu::None;
                    }
                    state->rechrome = true;
                }
            },
            row.checked.value_or(false) ? Common::palette().chosen_edge : Common::palette().control);
        menu_parts.add(row.label, box);
        at -= step;
    }
}

void VoicedWorkflow::State::say(std::string message)
{
    note = std::move(message);
    describe();
}

float VoicedWorkflow::State::pane_heading(const Kinesis::AABB2D& box, const std::string& title,
    const std::vector<std::pair<std::string, void (*)(State&)>>& buttons, void (*close)(State&))
{
    const auto& look = Common::palette();
    View::dress(*surface, fixed,
        { .min = { box.min.x - metrics.pad.x, box.min.y - metrics.pad.y }, .max = { box.max.x + metrics.pad.x, box.max.y + metrics.pad.y } },
        look.ground, 6.0F);
    const std::string cross = Portal::Text::icon_or(Portal::Text::Icon::Close, "x");
    const float square = metrics.width_of(cross);
    const Kinesis::AABB2D close_box { .min = { box.max.x - square, box.max.y - metrics.row }, .max = box.max };
    float names_end = close_box.min.x - metrics.gap.x;
    for (const auto& [caption, act] : buttons) {
        const float wide = metrics.width_of(caption);
        const Kinesis::AABB2D at { .min = { names_end - wide, box.max.y - metrics.row }, .max = { names_end, box.max.y } };
        View::button(*surface, metrics, fixed, at, caption, [weak = self, act] {
            if (const auto state = weak.lock(); state && !state->closed) {
                act(*state);
            }
        });
        names_end = at.min.x - metrics.gap.x;
    }
    View::label(*surface, metrics, fixed,
        { .min = { box.min.x, box.max.y - metrics.row }, .max = { names_end, box.max.y } }, title, look.heading);
    View::button(*surface, metrics, fixed, close_box, cross, [weak = self, close] {
        if (const auto state = weak.lock(); state && !state->closed) {
            close(*state);
        }
    });
    return box.max.y - metrics.row - metrics.gap.y;
}

void VoicedWorkflow::State::resize_panel(float x)
{
    const float pixels = std::clamp((1.0F - metrics.margin.x - x - metrics.gap.x) / metrics.pixel.x,
        k_column_least, 0.95F / metrics.pixel.x);
    if (std::abs(pixels - panel_pixels) >= 1.0F) {
        panel_pixels = pixels;
        rechrome = true;
    }
}

std::shared_ptr<AudioPlayer> VoicedWorkflow::State::make_view(const std::shared_ptr<AudioSource>& source)
{
    const auto with = [weak = self](auto act) {
        return [weak, act] {
            if (const auto state = weak.lock(); state && !state->closed) {
                act(*state);
            }
        };
    };
    const auto on = [&with, held = std::weak_ptr<AudioSource>(source)](auto act) {
        return with([held, act](State& state) {
            if (const auto source = held.lock()) {
                act(state, source);
            }
        });
    };
    AudioPlayer::Events events {
        .pressed = on([](State& state, const std::shared_ptr<AudioSource>& source) {
            state.close_menu();
            state.activate(source); }),
        .play = on([](State& state, const std::shared_ptr<AudioSource>& source) {
            state.activate(source);
            source->sounding() ? state.subject.stop() : state.subject.play();
        }),
        .switched = on([](State& state, const std::shared_ptr<AudioSource>& source) {
            state.set_editing(source, !source->editing);
            state.activate(source);
        }),
        .selected = with([](State& state) { state.describe(); }),
        .recapture = on([](State& state, const std::shared_ptr<AudioSource>& source) {
            state.activate(source);
            static_cast<void>(state.capture(source));
        }),
        .taken = with([](State& state) { state.open_records(); }),
        .sought = on([](State& state, const std::shared_ptr<AudioSource>& source) { state.subject.scrub(source); }),
        .released = with([](State& state) { state.subject.release_scrub(); }),
    };
    if (source->editing) {
        return std::make_shared<AudioEditor>(*surface, source, std::move(events), plots);
    }
    return std::make_shared<AudioPlayer>(*surface, source, std::move(events));
}

void VoicedWorkflow::State::arrange()
{
    const auto focus = surface->ctx().focused();
    const bool keyed = !focus || std::ranges::any_of(views, [&](const auto& one) { return one->owns(*focus); });
    for (const auto& one : views) {
        one->clear();
    }
    views.clear();

    const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y - metrics.pad.y;
    const float lowest = -1.0F + metrics.margin.y + metrics.pad.y;
    const float between = metrics.margin.y + 2.0F * metrics.pad.y;
    const float space = highest - lowest;

    std::vector<std::shared_ptr<AudioPlayer>> all;
    std::vector<float> least;
    for (const auto& source : subject.sources) {
        all.push_back(make_view(source));
        least.push_back(all.back()->least_height());
    }
    const size_t count = all.size();
    if (count == 0) {
        first_shown = last_start = 0;
        describe();
        return;
    }

    last_start = count - 1;
    float used = least[last_start];
    while (last_start > 0 && used + between + least[last_start - 1] <= space) {
        used += between + least[--last_start];
    }
    first_shown = std::min(first_shown, last_start);

    size_t end = first_shown + 1;
    used = least[first_shown];
    float total = all[first_shown]->weight();
    while (end < count && used + between + least[end] <= space) {
        used += between + least[end];
        total += all[end]->weight();
        ++end;
    }

    const float spare = std::max(space - used, 0.0F);
    float top = highest;
    for (size_t i = first_shown; i < end; ++i) {
        const float height = std::min(least[i] + spare * all[i]->weight() / total, space);
        views.push_back(all[i]);
        all[i]->build(top, top - height, edge);
        bind(*all[i]);
        top -= height + between;
    }

    if (const auto here = keyed ? view_of(subject.active) : nullptr) {
        surface->ctx().set_focus(here->backdrop());
    }
    describe();
}

void VoicedWorkflow::State::bind(const AudioPlayer& view)
{
    const auto key = [this, &view](IO::Keys pressed, void (*act)(State&)) {
        surface->ctx().on_press(view.backdrop(), pressed, [weak = self, act](uint32_t) {
            if (const auto state = weak.lock(); state && !state->closed) {
                act(*state);
            }
        });
    };
    key(IO::Keys::Escape, [](State& state) {
        if (state.menu_open != Menu::None) {
            state.close_menu();
        } else if (state.render_shown) {
            state.show_render(false);
        } else if (state.edit_shown) {
            state.show_edit(false);
        } else if (state.regions_shown) {
            state.show_regions(false);
        } else if (state.analysis_shown) {
            state.show_analysis(false);
        } else if (state.stack_shown) {
            state.show_stack(false);
        }
    });
    key(IO::Keys::LeftBracket, [](State& state) { static_cast<void>(state.select_edge(false, state.shifted())); });
    key(IO::Keys::RightBracket, [](State& state) { static_cast<void>(state.select_edge(true, state.shifted())); });
    key(static_cast<IO::Keys>('{'), [](State& state) { static_cast<void>(state.select_edge(false, true)); });
    key(static_cast<IO::Keys>('}'), [](State& state) { static_cast<void>(state.select_edge(true, true)); });
    key(IO::Keys::Space, [](State& state) {
        state.subject.active&& state.subject.active->sounding() ? state.subject.stop() : state.subject.play();
    });
    key(IO::Keys::L, [](State& state) {
        if (const auto here = state.view_of(state.subject.active)) {
            here->toggle_loop();
        }
    });
    key(IO::Keys::E, [](State& state) {
        if (const auto here = state.subject.active) {
            state.set_editing(here, !here->editing);
        }
    });
    key(IO::Keys::Z, [](State& state) { state.zoom_to_selection(); });
    key(IO::Keys::F, [](State& state) { static_cast<void>(state.focus()); });
    key(IO::Keys::N0, [](State& state) { state.show_all(); });
    key(IO::Keys::M, [](State& state) { state.subject.mark(); });
    key(IO::Keys::Delete, [](State& state) { state.subject.erase(); });
    key(IO::Keys::Enter, [](State& state) { static_cast<void>(state.subject.apply()); });
    key(IO::Keys::Backspace, [](State& state) { state.subject.revert(); });
    key(IO::Keys::N1, [](State& state) { state.show_plot(0, !state.plots[0]); });
    key(IO::Keys::N2, [](State& state) { state.show_plot(1, !state.plots[1]); });
    key(IO::Keys::N3, [](State& state) { state.show_plot(2, !state.plots[2]); });
    key(IO::Keys::PageUp, [](State& state) { state.scroll(-1); });
    key(IO::Keys::PageDown, [](State& state) { state.scroll(1); });
}

void VoicedWorkflow::State::describe()
{
    if (!built) {
        return;
    }
    for (const auto& one : views) {
        one->set_active(one->source() == subject.active);
    }
    std::string text;
    if (const auto here = subject.active) {
        if (views.size() < subject.sources.size()) {
            text = std::format("{}-{}/{}  ", first_shown + 1, first_shown + views.size(), subject.sources.size());
        }
        if (here->selected) {
            text += std::format("{:.2f}-{:.2f} s", static_cast<double>(here->selected->first) / here->rate,
                static_cast<double>(here->selected->second) / here->rate);
        }
        if (here->band) {
            const double hz = here->rate / Common::k_audio_window;
            text += std::format("  {:.0f}-{:.0f} Hz", static_cast<double>(here->band->first) * hz,
                static_cast<double>(here->band->second) * hz);
        }
        if (here->queued && !here->queued->regions.empty()) {
            text += std::format("  {} queued", here->queued->regions.size());
        }
    }
    if (!note.empty()) {
        text += (text.empty() ? "" : "  ") + note;
    }
    View::relabel(*surface, metrics, status, toolbar_box(status_left, 1.0F - metrics.margin.x), text);
}

void VoicedWorkflow::State::start()
{
    built = true;
    static_cast<void>(subject.adopt());
    if (const auto found = std::ranges::find(subject.sources, subject.active); found != subject.sources.end()) {
        first_shown = static_cast<size_t>(found - subject.sources.begin());
    }
    chrome();
    arrange();
}

void VoicedWorkflow::State::tick()
{
    if (closed) {
        return;
    }
    if (!built) {
        start();
        return;
    }
    if (recording && recording_seconds > 0.0
        && std::chrono::duration<double>(std::chrono::steady_clock::now() - recording_since).count() >= recording_seconds) {
        stop_recording();
    }
    const bool added = subject.adopt();
    for (const auto& one : { column, regions_operations }) {
        if (one) {
            one->hand_back();
        }
    }
    const auto extent = surface->extent();
    const bool resized = extent != built_extent && extent.x > 0 && extent.y > 0;
    const bool redone = std::exchange(rechrome, false) || resized || editor_tools != editing_active();
    bool retooled = false;
    if (redone) {
        chrome();
        rearrange = true;
    } else if (unmarking != marked_now() || editable != selection_editable() || actionable != has_actions() || focusable != zoomed() || marking != markable()) {
        build_toolbar();
        describe();
        retooled = true;
    }
    const bool arranged = std::exchange(rearrange, false) || added;
    if (arranged) {
        arrange();
    }
    release_removed();
    if (menu_open == Menu::None || !editor_tools) {
        drop_menu();
    } else if (menu_ids.empty() || arranged || redone || retooled) {
        build_menu();
    }
    if (column) {
        column->follow();
    }
    if (stack_view && stack_shown && !column_shown) {
        stack_view->follow();
    }
    if (analysis_view && analysis_shown && !column_shown && !stack_shown) {
        analysis_view->follow();
    }
    if (edit_view && edit_shown && !column_shown) {
        edit_view->follow();
    }
    if (render_view && render_shown && !column_shown) {
        if (render_signature() != render_laid) {
            rechrome = true;
        } else {
            render_view->follow();
        }
    }
    if (regions_view && regions_shown && !column_shown) {
        if (regions_signature() != regions_laid) {
            rechrome = true;
        } else {
            regions_view->follow();
            if (regions_operations && regions_operations_shown) {
                regions_operations->follow();
            }
        }
    }
    for (const auto& one : views) {
        if (one->follow()) {
            rearrange = true;
        }
    }
}

void VoicedWorkflow::State::scroll(int by)
{
    const size_t next = Kinesis::scroll_first(first_shown, by, last_start);
    if (next != first_shown) {
        first_shown = next;
        rearrange = true;
    }
}

void VoicedWorkflow::State::activate(const std::shared_ptr<AudioSource>& source)
{
    if (!subject.holds(source)) {
        return;
    }
    const bool changed = subject.active != source;
    subject.active = source;
    if (!built) {
        return;
    }
    if (!view_of(source)) {
        const auto found = std::ranges::find(subject.sources, source);
        first_shown = static_cast<size_t>(found - subject.sources.begin());
        arrange();
    }
    if (const auto here = view_of(source)) {
        surface->ctx().set_focus(here->backdrop());
    }
    if (changed) {
        describe();
    }
}

void VoicedWorkflow::State::set_editing(const std::shared_ptr<AudioSource>& source, bool editing)
{
    if (!subject.holds(source) || source->editing == editing) {
        return;
    }
    source->editing = editing;
    rearrange = true;
}

void VoicedWorkflow::State::redraw_active()
{
    if (const auto here = view_of(subject.active)) {
        here->draw();
    }
    describe();
}

void VoicedWorkflow::State::zoom_to_selection()
{
    const auto here = subject.active;
    if (!here || !here->selected) {
        return;
    }
    if (const auto view = view_of(subject.active)) {
        view->zoom(*here->selected);
    } else {
        here->view = *here->selected;
    }
}

void VoicedWorkflow::State::show_all()
{
    const auto here = subject.active;
    if (!here) {
        return;
    }
    if (const auto view = view_of(subject.active)) {
        view->show_all();
    } else {
        here->view = { 0, here->length };
    }
}

bool VoicedWorkflow::State::select_edge(bool end, bool band)
{
    const auto view = view_of(subject.active);
    return view && view->set_edge(end, band);
}

bool VoicedWorkflow::State::shifted() const
{
    return has_flag(surface->ctx().modifiers(), IO::Modifiers::Shift);
}

bool VoicedWorkflow::State::focus()
{
    const auto view = view_of(subject.active);
    return view && view->focus();
}

void VoicedWorkflow::State::set_visible(const std::shared_ptr<AudioSource>& source, size_t plot, bool visible)
{
    if (!subject.holds(source) || plot >= source->hidden.size() || source->hidden[plot] != visible) {
        return;
    }
    source->hidden[plot] = !visible;
    if (source->editing && view_of(source) && plots[plot]) {
        rearrange = true;
    }
}

void VoicedWorkflow::State::view_closed()
{
    subject.adopting = false;
    static_cast<void>(subject.adopt(true));
}

void VoicedWorkflow::State::close()
{
    if (closed) {
        return;
    }
    subject.stop_all();
    stop_recording();
    closed = true;
    captures.clear();
    spawned.clear();
    records_window.reset();
    for (const auto& source : subject.sources) {
        source->map_windows.clear();
    }
    if (!surface || !Forma::is_initialized()) {
        return;
    }
    for (const auto& one : views) {
        one->clear();
    }
    views.clear();
    release_removed();
    drop_menu();
    operations_window.reset();
    if (column) {
        column->clear();
        column.reset();
    }
    if (stack_view) {
        stack_view->clear();
        stack_view.reset();
    }
    if (analysis_view) {
        analysis_view->clear();
        analysis_view.reset();
    }
    if (render_view) {
        render_view->clear();
        render_view.reset();
    }
    if (edit_view) {
        edit_view->clear();
        edit_view.reset();
    }
    if (regions_view) {
        regions_view->clear();
        regions_view.reset();
    }
    if (panel_divider) {
        Forma::destroy(*surface, *std::exchange(panel_divider, std::nullopt));
    }
    regions_operations_window.reset();
    render_window.reset();
    if (regions_operations) {
        regions_operations->clear();
        regions_operations.reset();
    }
    surface->destroy(fixed);
    surface->destroy(toolbar_ids);
    Forma::destroy(*surface, anchor);
}

} // namespace MayaFlux::Yantra::Voiced
