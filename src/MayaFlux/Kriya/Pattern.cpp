#include "Pattern.hpp"

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

namespace MayaFlux::Kriya {

namespace Detail {

    void keep_state(Vruta::Routine& routine, PatternState state)
    {
        state.value.reserve(4);
        routine.set_state(std::move(state));
    }

} // namespace Detail

std::shared_ptr<Vruta::Routine> pattern(
    std::function<std::any(uint64_t)> pattern_func,
    std::function<void(std::any)> callback,
    std::function<bool(uint64_t)> ready,
    Vruta::ProcessingToken token)
{
    return pattern<uint64_t>(std::move(pattern_func), std::move(callback), std::move(ready), token);
}

} // namespace MayaFlux::Kriya
