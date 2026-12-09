#pragma once

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

/**
 * @file TreeWindow.hpp
 * @brief An AccessorTree in a window of its own.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @class TreeWindow
 * @brief A tree presented in a new window, with lists drawn in their rows and repeated records as tables.
 *
 * It appears on the window's first frame and scrolls with the wheel. A row whose accessor carries a ConfigNote
 * shows it in a box beside the row while the pointer is over it. Letting go
 * of this closes it. Needs Portal::Forma running.
 *
 * @code
 * auto window = std::make_unique<TreeWindow>(members(record), "record");
 * @endcode
 */
class MAYAFLUX_API TreeWindow {
public:
    /** @param title Of the window, which is numbered after it. */
    TreeWindow(AccessorTree tree, const std::string& title);
    ~TreeWindow();

    TreeWindow(const TreeWindow&) = delete;
    TreeWindow& operator=(const TreeWindow&) = delete;
    TreeWindow(TreeWindow&&) = delete;
    TreeWindow& operator=(TreeWindow&&) = delete;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Yantra::Common
