#include "DefaultEditors.hpp"

namespace MayaFlux::Yantra::Common {

std::vector<Portal::Forma::Editor> default_editors(const Accessor& accessor)
{
    if (!accessor.writable()) {
        return {};
    }
    if (accessor.as<bool>()) {
        return { Portal::Forma::toggle_editor() };
    }
    if (const ControlType* type = accessor.facets.get<ControlType>(); type && !type->names.empty()) {
        if (type->combines) {
            return { Portal::Forma::choice_editor() };
        }
        if (type->enumeration) {
            return { Portal::Forma::dropdown_editor() };
        }
    }
    if (accessor.parsable()) {
        return { Portal::Forma::text_editor() };
    }
    return {};
}

} // namespace MayaFlux::Yantra::Common
