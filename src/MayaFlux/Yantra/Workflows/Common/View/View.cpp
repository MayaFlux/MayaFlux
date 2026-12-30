#include "View.hpp"

namespace MayaFlux::Yantra::Common::View {

std::vector<bool> shaded_rows(const std::vector<bool>& value)
{
    std::vector<bool> out;
    out.reserve(value.size());
    size_t run = 0;
    for (const bool row : value) {
        run = row ? run + 1 : 0;
        out.push_back(row && run % 2 == 0);
    }
    return out;
}

} // namespace MayaFlux::Yantra::Common::View
