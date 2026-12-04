#pragma once

#include "Bridge.hpp"

#include "MayaFlux/Nodes/Network/Control.hpp"

/**
 * @file ControlSource.hpp
 * @brief A Bridge state as the source of a network or operator control.
 */

namespace MayaFlux::Portal::Forma {

/**
 * @brief A Control that reads a state's value every block.
 *
 * The state is carried across in a ControlValue, which is written on the frame
 * and may be read from any thread, so the block never reads the state itself.
 * Setting a value on the control later drops the source, as for a node.
 *
 * @code
 * physics->set({ .drag = control_source(bridge(), fader.state) });
 * @endcode
 *
 * @tparam T A type a ControlValue holds.
 * @param bridge The Bridge the state is registered or attached with.
 */
template <typename T>
    requires ControlValue::is_value<T>
[[nodiscard]] Nodes::Network::Control control_source(Bridge& bridge, const std::shared_ptr<MappedState<T>>& state)
{
    if (!state)
        return {};

    const auto cell = std::make_shared<ControlValue>(state->value);
    bridge.deliver(state, [cell](const T& next) { cell->observe(next); });
    return Nodes::Network::Control::reading<T>([cell] { return cell->template value<T>(); });
}

} // namespace MayaFlux::Portal::Forma
