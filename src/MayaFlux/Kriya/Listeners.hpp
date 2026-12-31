#pragma once

#include "MayaFlux/Vruta/WindowEventSource.hpp"

/**
 * @file Listeners.hpp
 * @brief What the handlers of Kriya listen to, kept as the state of their coroutines.
 */

namespace MayaFlux::Core {
class Window;
}

namespace MayaFlux::Kriya {

/** @brief The window a window_event() handler listens to and what it waits for there. All key, mouse and window handlers are one. */
struct WindowListener {
    std::weak_ptr<Core::Window> window;
    Vruta::WindowEventFilter filter;
    std::optional<IO::MouseButtons> drags; ///< The button of mouse_dragged(), whose motion carries none and so passes no filter for it
};

/** @brief The source an on_signal(), on_signal_matching() or message_received() handler listens to. */
struct SignalListener {
    std::weak_ptr<Vruta::EventSource> source;
    std::type_index type; ///< Of what the source sends
    bool chooses {}; ///< Whether a predicate decides what reaches the callback
};

} // namespace MayaFlux::Kriya
