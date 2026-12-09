#include "VoicedWorkflowState.hpp"

namespace MayaFlux::Yantra::Voiced {
namespace {

    Forma::Surface open_window(const VoicedOptions& options)
    {
        if (!Forma::is_initialized()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "VoicedWorkflow needs Portal::Forma running");
        }
        static uint64_t next {};
        const uint64_t number = next++;
        const std::string title = number ? std::format("{} ({})", options.title, number + 1) : options.title;
        return Forma::create_surface(
            Core::WindowCreateInfo { .title = title, .width = options.width, .height = options.height },
            std::format("voiced_{}", number));
    }

}

VoicedWorkflow::VoicedWorkflow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    VoicedOptions options)
    : m_state(std::make_shared<State>(scheduler, buffer_manager, std::move(options)))
{
    m_state->self = m_state;
}

VoicedWorkflow::VoicedWorkflow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    Portal::Forma::Surface surface,
    VoicedOptions options)
    : VoicedWorkflow(scheduler, buffer_manager, std::move(options))
{
    show(std::move(surface));
}

void VoicedWorkflow::show()
{
    if (!m_state->surface) {
        show(open_window(m_state->options));
    }
}

void VoicedWorkflow::show(Portal::Forma::Surface surface)
{
    if (!Forma::is_initialized()) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "VoicedWorkflow: a view needs Portal::Forma running");
    }
    if (m_state->surface) {
        return;
    }
    m_state->surface.emplace(std::move(surface));
    m_state->subject.adopting = true;
    m_state->anchor = m_state->surface->layer().add(Forma::Element {}.with_name("voiced_view").non_interactive()).id();
    m_state->surface->ctx().on_close(m_state->anchor, [weak = std::weak_ptr<State>(m_state)] {
        if (const auto state = weak.lock()) {
            state->view_closed();
        }
    });
    Forma::bridge().spawn_sync(m_state->surface->layer(), m_state->anchor,
        [weak = std::weak_ptr<State>(m_state)] {
            if (const auto state = weak.lock()) {
                state->tick();
            }
        });
}

bool VoicedWorkflow::has_view() const { return m_state->surface.has_value(); }

VoicedWorkflow::~VoicedWorkflow()
{
    m_state->close();
}

std::shared_ptr<Common::AudioSource> VoicedWorkflow::add(std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name)
{
    auto source = m_state->subject.make_source(std::move(stream), std::move(name));
    m_state->subject.take_in(source);
    return source;
}

bool VoicedWorkflow::remove(const std::shared_ptr<Common::AudioSource>& source) { return m_state->remove(source); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::add(const ContainerIO& answer, std::string name)
{
    return add(std::dynamic_pointer_cast<Kakshya::DynamicSoundStream>(answer.data), std::move(name));
}

DataIO VoicedWorkflow::samples(const std::shared_ptr<Common::AudioSource>& source, std::optional<Stretch> over) const
{
    if (!m_state->subject.holds(source)) {
        return {};
    }
    const Stretch stretch = over.value_or(Stretch { 0, source->length });
    const uint64_t end = std::min(stretch.second, source->length);
    if (stretch.first >= end) {
        return {};
    }
    const auto channels = Common::channels_of(*source, { stretch.first, end });
    std::shared_ptr<Kakshya::DynamicSoundStream> held = source->stream;
    if (stretch.first > 0 || end < source->length) {
        held = std::make_shared<Kakshya::DynamicSoundStream>(
            static_cast<uint32_t>(source->rate), static_cast<uint32_t>(channels.size()));
        held->write_frames(std::vector<std::span<const double>>(channels.begin(), channels.end()), 0);
    }
    return DataIO { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()),
        std::shared_ptr<Kakshya::SignalSourceContainer>(held) };
}

std::shared_ptr<Common::AudioSource> VoicedWorkflow::splice(const std::shared_ptr<Common::AudioSource>& from,
    const DataIO& answer, const std::string& name, std::optional<Stretch> over)
{
    if (!m_state->subject.holds(from)) {
        return nullptr;
    }
    const Stretch stretch = over.value_or(Stretch { 0, from->length });
    const uint64_t end = std::min(stretch.second, from->length);
    std::vector<std::vector<double>> result;
    for (const auto& variant : answer.data) {
        const auto values = Kakshya::convert_variant<double>(variant);
        result.emplace_back(values.begin(), values.end());
    }
    if (stretch.first >= end || std::ranges::all_of(result, [](const auto& channel) { return channel.empty(); })) {
        return nullptr;
    }
    return m_state->subject.splice(from, { stretch.first, end }, result, std::max(from->stream->get_num_channels(), 1U), name);
}

std::vector<DataIO> VoicedWorkflow::samples(const std::shared_ptr<Common::AudioSource>& source,
    const std::shared_ptr<Kakshya::RegionGroup>& group, bool each) const
{
    if (!m_state->subject.holds(source) || !group) {
        return {};
    }
    const auto given = Common::given_of(*source, *group);
    if (given.empty()) {
        return {};
    }
    const auto datum = [&source](const Planar& channels) {
        return DataIO { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()),
            std::shared_ptr<Kakshya::SignalSourceContainer>(Common::stream_of(channels, source->rate)) };
    };
    std::vector<DataIO> out;
    if (each) {
        for (const auto& [stretch, piece] : given) {
            out.push_back(datum(piece));
        }
    } else {
        out.push_back(datum(Common::joined(given)));
    }
    return out;
}

RegionGroupIO VoicedWorkflow::answered(const std::shared_ptr<Common::AudioSource>& source,
    const std::shared_ptr<Kakshya::RegionGroup>& group, const std::vector<DataIO>& answers,
    bool each, const std::string& name) const
{
    if (!m_state->subject.holds(source) || !group) {
        return {};
    }
    std::vector<Stretch> over;
    for (const auto& region : group->regions) {
        if (const auto stretch = Common::stretch_of(region, source->length)) {
            over.push_back(*stretch);
        }
    }
    std::vector<Planar> heard;
    for (const auto& answer : answers) {
        heard.push_back(Common::planar_of(answer));
    }
    return Common::answered(*source, over, heard, each, name);
}

std::shared_ptr<Common::AudioSource> VoicedWorkflow::place(const std::shared_ptr<Common::AudioSource>& source,
    const RegionGroupIO& answer, bool in_place, uint32_t crossfade, const std::string& name, bool overlap_add)
{
    return m_state->subject.holds(source) ? m_state->subject.place(source, answer, in_place, crossfade, name, overlap_add) : nullptr;
}

std::shared_ptr<Common::CaptureSubject> VoicedWorkflow::capture(const std::shared_ptr<Common::AudioSource>& replacing)
{
    return m_state->capture(replacing);
}

std::vector<std::shared_ptr<Common::AudioSource>> VoicedWorkflow::sources() const { return m_state->subject.sources; }

void VoicedWorkflow::activate(const std::shared_ptr<Common::AudioSource>& source) { m_state->activate(source); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::active() const { return m_state->subject.active; }

void VoicedWorkflow::set_editing(const std::shared_ptr<Common::AudioSource>& source, bool editing) { m_state->set_editing(source, editing); }

std::optional<VoicedWorkflow::Stretch> VoicedWorkflow::selection() const
{
    const auto here = m_state->subject.active;
    return here ? here->selected : std::nullopt;
}

void VoicedWorkflow::select(uint64_t first, uint64_t end)
{
    const auto here = m_state->subject.active;
    if (!here) {
        return;
    }
    end = std::min(end, here->length);
    here->selected = end > first ? std::optional<Stretch> { { first, end } } : std::nullopt;
    if (here->selected) {
        here->position.reset();
    }
    if (const auto view = m_state->view_of(here)) {
        view->show_selection();
    }
    m_state->describe();
}

VoicedWorkflow::Stretch VoicedWorkflow::shown() const
{
    const auto here = m_state->subject.active;
    return here ? here->view : Stretch {};
}

void VoicedWorkflow::zoom_to_selection() { m_state->zoom_to_selection(); }

void VoicedWorkflow::show_all() { m_state->show_all(); }

void VoicedWorkflow::show_plot(VoicedPlot plot, bool shown) { m_state->show_plot(static_cast<size_t>(plot), shown); }

bool VoicedWorkflow::plot_shown(VoicedPlot plot) const { return m_state->plots[static_cast<size_t>(plot)]; }

void VoicedWorkflow::set_visible(const std::shared_ptr<Common::AudioSource>& source, VoicedPlot plot, bool visible)
{
    m_state->set_visible(source, static_cast<size_t>(plot), visible);
}

bool VoicedWorkflow::visible(const std::shared_ptr<Common::AudioSource>& source, VoicedPlot plot) const
{
    const auto index = static_cast<size_t>(plot);
    return m_state->subject.holds(source) && source->editing && m_state->plots[index] && !source->hidden[index];
}

bool VoicedWorkflow::focus() { return m_state->focus(); }

void VoicedWorkflow::draw_level(uint64_t from, double from_gain, uint64_t to, double to_gain)
{
    if (const auto here = m_state->subject.active) {
        here->level.stroke(from, std::clamp(from_gain, 0.0, 2.0), to, std::clamp(to_gain, 0.0, 2.0));
        here->reconcile_stack();
        m_state->redraw_active();
    }
}

void VoicedWorkflow::draw_pitch(uint64_t from, double from_hz, uint64_t to, double to_hz)
{
    if (const auto here = m_state->subject.active; here && from_hz > 0.0 && to_hz > 0.0) {
        here->target.stroke(from, std::log2(from_hz), to, std::log2(to_hz));
        here->reconcile_stack();
        m_state->redraw_active();
    }
}

void VoicedWorkflow::revert() { m_state->subject.revert(); }

std::optional<Stretch> VoicedWorkflow::band() const
{
    const auto here = m_state->subject.active;
    return here ? here->band : std::nullopt;
}

void VoicedWorkflow::select_band(uint64_t first, uint64_t end) { m_state->subject.select_band(first, end); }

std::vector<std::pair<Common::AudioAction, bool>> VoicedWorkflow::stack() const
{
    const auto here = m_state->subject.active;
    if (!here) {
        return {};
    }
    here->reconcile_stack();
    return here->stack;
}

bool VoicedWorkflow::edit(double inside_gain, double outside_gain)
{
    return m_state->subject.edit(inside_gain, outside_gain);
}

bool VoicedWorkflow::edit(std::vector<Common::EditConfig> configs)
{
    return m_state->subject.edit(std::move(configs));
}

void VoicedWorkflow::show_edit(bool shown) { m_state->show_edit(shown); }

bool VoicedWorkflow::edit_shown() const { return m_state->edit_shown; }

std::shared_ptr<Common::AnalysisView> VoicedWorkflow::edit_panel() const
{
    return m_state->edit_shown && !m_state->column_shown ? m_state->edit_view : nullptr;
}

std::vector<std::string> VoicedWorkflow::render_regions(const std::shared_ptr<Kakshya::RegionGroup>& group,
    const Common::SoundRenderConfig& config)
{
    return m_state->subject.render_regions(group, config);
}

std::vector<std::string> VoicedWorkflow::render_taps(const Common::SoundRenderConfig& config)
{
    return m_state->subject.render_taps(config);
}

std::vector<std::string> VoicedWorkflow::render_lanes(const std::vector<std::shared_ptr<Common::AudioSource>>& lanes,
    const Common::SoundRenderConfig& config)
{
    return m_state->subject.render_lanes(lanes, config);
}

bool VoicedWorkflow::record(const Common::SoundRenderConfig& config) { return m_state->start_recording(config); }

void VoicedWorkflow::stop_recording() { m_state->stop_recording(); }

bool VoicedWorkflow::recording() const { return m_state->recording.has_value(); }

std::shared_ptr<Common::SoundRenderConfig> VoicedWorkflow::render_config() const { return m_state->render_settings; }

void VoicedWorkflow::show_render(bool shown) { m_state->show_render(shown); }

bool VoicedWorkflow::render_shown() const { return m_state->render_shown; }

std::shared_ptr<Common::ConfigView> VoicedWorkflow::render_panel() const
{
    return m_state->render_shown && !m_state->column_shown ? m_state->render_view : nullptr;
}

std::optional<Kinesis::AABB2D> VoicedWorkflow::toolbar_area(std::string_view part) const
{
    if (const auto found = m_state->toolbar_parts.at(part)) {
        return found;
    }
    return m_state->menu_parts.at(part);
}

void VoicedWorkflow::show_stack(bool shown) { m_state->show_stack(shown); }

void VoicedWorkflow::show_analysis(bool shown) { m_state->show_analysis(shown); }

bool VoicedWorkflow::analysis_shown() const { return m_state->analysis_shown; }

std::shared_ptr<Common::AnalysisView> VoicedWorkflow::analysis_panel() const
{
    return m_state->analysis_shown && !m_state->stack_shown && !m_state->column_shown ? m_state->analysis_view : nullptr;
}

void VoicedWorkflow::show_regions(bool shown) { m_state->show_regions(shown); }

bool VoicedWorkflow::regions_shown() const { return m_state->regions_shown; }

std::shared_ptr<Common::ConfigView> VoicedWorkflow::regions_panel() const
{
    return m_state->regions_shown && !m_state->column_shown ? m_state->regions_view : nullptr;
}

bool VoicedWorkflow::stack_shown() const { return m_state->stack_shown; }

std::shared_ptr<Common::StackView> VoicedWorkflow::stack_panel() const
{
    return m_state->stack_shown && !m_state->column_shown ? m_state->stack_view : nullptr;
}

void VoicedWorkflow::remove_row(size_t row) { m_state->subject.remove_row(row); }

void VoicedWorkflow::enable_row(size_t row, bool on) { m_state->subject.enable_row(row, on); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply(size_t rows) { return m_state->subject.apply(rows); }

std::vector<std::pair<std::string, std::string>> VoicedWorkflow::measures() const
{
    return AudioSubject::offered_measures();
}

std::shared_ptr<Common::AudioCurves> VoicedWorkflow::add_measure(const std::shared_ptr<Common::AudioSource>& source, size_t index)
{
    return m_state->subject.add_measure(source, index);
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::operations() { return m_state->open_operations(); }

void VoicedWorkflow::close_operations() { m_state->close_operations(); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply_operation() { return m_state->apply_operation(); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply_operation(const std::shared_ptr<Kakshya::RegionGroup>& over,
    bool each, bool in_place, uint32_t crossfade, bool overlap_add)
{
    return m_state->apply_operation(over, m_state->regions_picks(), each, in_place, overlap_add, crossfade);
}

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply_operation(const std::shared_ptr<std::vector<Kakshya::RegionSegment>>& over,
    bool each, bool in_place, uint32_t crossfade, bool overlap_add)
{
    return m_state->apply_operation(over, m_state->regions_picks(), each, in_place, overlap_add, crossfade);
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::regions_operations() const
{
    return m_state->regions_picks();
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::open_regions_operations() { return m_state->open_regions_operations(); }

AccessorTree VoicedWorkflow::records() const { return m_state->subject.records(); }

void VoicedWorkflow::mark() { m_state->subject.mark(); }

void VoicedWorkflow::erase() { m_state->subject.erase(); }

std::vector<std::pair<uint64_t, double>> VoicedWorkflow::pitch(const std::shared_ptr<Common::AudioSource>& source) const
{
    std::vector<std::pair<uint64_t, double>> out;
    if (m_state->subject.holds(source)) {
        for (size_t i = 0; i < source->pitch_at.size(); ++i) {
            out.emplace_back(source->pitch_at[i], source->pitch_sure[i] >= Common::k_pitch_sure ? source->pitch_hz[i] : 0.0);
        }
    }
    return out;
}

void VoicedWorkflow::play() { m_state->subject.play(); }

void VoicedWorkflow::stop() { m_state->subject.stop(); }

void VoicedWorkflow::stop_all() { m_state->subject.stop_all(); }

bool VoicedWorkflow::playing() const
{
    const auto here = m_state->subject.active;
    return here && here->sounding();
}

std::shared_ptr<Common::AudioPlayer> VoicedWorkflow::view(const std::shared_ptr<Common::AudioSource>& source) const
{
    return m_state->view_of(source);
}

Portal::Forma::Surface& VoicedWorkflow::surface()
{
    if (!m_state->surface) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "VoicedWorkflow: there is no view, show() makes one");
    }
    return *m_state->surface;
}

} // namespace MayaFlux::Yantra::Voiced
