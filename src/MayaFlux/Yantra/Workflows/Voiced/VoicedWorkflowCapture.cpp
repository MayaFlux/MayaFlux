#include "VoicedWorkflowState.hpp"

namespace MayaFlux::Yantra::Voiced {

void VoicedWorkflow::State::open_records()
{
    auto tree = subject.records();
    if (tree.trees.empty()) {
        return;
    }
    const std::string title = tree.name;
    records_window.reset();
    records_window = std::make_unique<Common::TreeWindow>(std::move(tree), title);
}

std::shared_ptr<Common::CaptureSubject> VoicedWorkflow::State::capture(const std::shared_ptr<AudioSource>& old)
{
    const auto on_scheduler = scheduler.lock();
    const auto manager = buffers.lock();
    if ((old && !subject.holds(old)) || !on_scheduler || !manager || !Forma::is_initialized()) {
        return nullptr;
    }
    std::erase_if(captures, [](const auto& one) { return !one.second->open(); });

    auto held = std::make_shared<std::weak_ptr<Common::CaptureSubject>>();
    const auto send = [weak = self, held](auto act) {
        return [weak, held, act] {
            const auto state = weak.lock();
            const auto subject = held->lock();
            if (state && !state->closed && subject && !subject->taken().empty()) {
                act(*state, subject->taken(), subject->taken_by());
            }
        };
    };
    using Streams = Common::CaptureSubject::Streams;
    using Recipe = std::optional<Common::CaptureRecipe>;

    std::vector<Common::ConfigAction> destinations {
        { .name = "add here", .run = send([](State& state, const Streams& taken, const Recipe& made) {
             state.add_takes(taken, 0, "take", made);
         }) },
        { .name = "new Voiced", .run = send([](State& state, const Streams& taken, const Recipe& made) {
             state.spawn(taken, made);
         }) },
    };
    if (old) {
        destinations.push_back({ .name = "replace", .run = send([replaced = std::weak_ptr<AudioSource>(old)](State& state, const Streams& taken, const Recipe& made) {
                                    state.replace(replaced.lock(), taken, made);
                                }) });
    }

    auto window = std::make_unique<Common::CaptureWindow>(on_scheduler, manager, options.io,
        std::move(destinations), old ? "Capture: " + old->name : std::string("Capture"));
    auto subject = window->subject();
    *held = subject;
    if (old) {
        if (old->made_from) {
            subject->restore(*old->made_from, old->name);
        } else {
            subject->offer(old->stream, old->name);
            if (manager->get_num_input_channels() > 0) {
                subject->use(uint32_t { 0 });
            }
        }
    }
    captures.emplace_back(old, std::move(window));
    return subject;
}

void VoicedWorkflow::State::add_takes(const Common::CaptureSubject::Streams& taken, size_t from, const std::string& name,
    const std::optional<Common::CaptureRecipe>& made)
{
    static_cast<void>(subject.adopt());
    const size_t before = subject.sources.size();
    for (size_t i = from; i < taken.size(); ++i) {
        try {
            auto source = subject.make_source(taken[i], name);
            source->made_from = made;
            subject.sources.push_back(std::move(source));
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: a captured piece was not added: {}", e.what());
        }
    }
    if (subject.sources.size() > before) {
        subject.active = subject.sources[before];
        first_shown = before;
        rearrange = true;
    }
}

void VoicedWorkflow::State::spawn(const Common::CaptureSubject::Streams& taken, const std::optional<Common::CaptureRecipe>& made)
{
    const auto on_scheduler = scheduler.lock();
    const auto manager = buffers.lock();
    if (!on_scheduler || !manager) {
        return;
    }
    auto other = std::make_unique<VoicedWorkflow>(on_scheduler, manager, options);
    other->show();
    size_t added = 0;
    for (const auto& stream : taken) {
        try {
            auto source = other->m_state->subject.make_source(stream, "take");
            source->made_from = made;
            added += other->m_state->subject.incoming.push(std::move(source)) ? 1 : 0;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: a captured piece was not added: {}", e.what());
        }
    }
    if (added < taken.size()) {
        MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: a new view took {} of {} pieces at once", added, taken.size());
    }
    spawned.push_back(std::move(other));
}

void VoicedWorkflow::State::replace(const std::shared_ptr<AudioSource>& old, const Common::CaptureSubject::Streams& taken,
    const std::optional<Common::CaptureRecipe>& made)
{
    if (!old || !subject.holds(old)) {
        add_takes(taken, 0, "take", made);
        return;
    }
    if (taken.front() == old->stream) {
        return;
    }
    std::shared_ptr<AudioSource> source;
    try {
        source = subject.make_source(taken.front(), old->name);
    } catch (const std::exception& e) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: '{}' was not replaced: {}", old->name, e.what());
        return;
    }
    source->made_from = made;
    source->editing = old->editing;
    source->hidden = old->hidden;
    source->loop = old->loop;

    old->stop_audition();
    old->stop_taps();
    old->map_windows.clear();

    for (const auto& tap : old->taps) {
        source->volume = tap.setting.level;
        source->speed = tap.setting.speed;
        const uint64_t end = std::min(tap.setting.end_frame, source->length);
        const uint64_t first = std::min(tap.setting.start_frame, end > 2 ? end - 2 : 0);
        const auto made_tap = source->add_tap({ first, end });
        if (!made_tap) {
            continue;
        }
        source->loop_tap(*made_tap, tap.setting.loop);
        source->reverse_tap(*made_tap, tap.setting.backward);
        for (const auto& seat : tap.seats) {
            source->route_tap(*made_tap, seat.output, true);
        }
        const bool first_output = std::ranges::any_of(tap.seats, [](const auto& seat) { return seat.output == 0; });
        if (!first_output) {
            source->route_tap(*made_tap, 0, false);
        }
        if (tap.curve) {
            source->set_tap_curve(*made_tap, tap.curve);
        }
    }
    source->volume = old->volume;
    source->speed = old->speed;

    *old = std::move(*source);
    subject.active = old;
    rearrange = true;
    add_takes(taken, 1, old->name, made);
}

} // namespace MayaFlux::Yantra::Voiced
