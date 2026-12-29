#pragma once

#include "FunctionCall.hpp"

namespace MayaFlux::Reflect {

/**
 * @class CallTrail
 * @brief The calls run on a host, in order, each kept as the call that makes what
 *        only code can set up, so a loaded state can follow them again.
 *
 * A host holds one and forwards its own configure() to run(), for what a call
 * names and nothing else can, such as a typed influence, a time map or a
 * broadcast trigger. With @p Made, the things a run added that the host would
 * otherwise save on its own are marked, so saving writes the call alone.
 * Belongs to the thread that sets the host up.
 *
 * @code
 * void configure(Reflect::FunctionCall call, const std::function<void(Emitter&)>& apply)
 * {
 *     m_trail.run(*this, std::move(call), apply, [this] { return sink_buffers(); });
 * }
 * @endcode
 *
 * @tparam Host The class configured.
 * @tparam Made What the host tells apart as made by a run, void for nothing. A weak_ptr
 *              for shared objects, which are then told apart by identity and not kept alive.
 */
template <typename Host, typename Made = void>
class CallTrail {
public:
    /** @brief Run @p apply on @p host and keep @p call. */
    void run(Host& host, FunctionCall call, const std::function<void(Host&)>& apply)
    {
        apply(host);
        m_calls.push_back(std::move(call));
    }

    /**
     * @brief Run @p apply on @p host, keep @p call, and mark as made what
     *        @p present lists afterwards that it did not list before.
     * @param present Lists the host's things of type Made as they are now.
     */
    template <typename Present>
        requires(!std::is_void_v<Made>)
    void run(Host& host, FunctionCall call, const std::function<void(Host&)>& apply, const Present& present)
    {
        const auto before = present();
        apply(host);
        for (const auto& thing : present()) {
            if (!holds(before, thing))
                m_made.push_back(thing);
        }
        m_calls.push_back(std::move(call));
    }

    /** @brief The calls run() was given, in order. */
    [[nodiscard]] const std::vector<FunctionCall>& calls() const noexcept { return m_calls; }

    /** @brief Whether a run made @p thing, so its call makes it again. */
    template <typename M = Made>
        requires(!std::is_void_v<M>)
    [[nodiscard]] bool made(const M& thing) const
    {
        return holds(m_made, thing);
    }

private:
    template <typename Held, typename Thing>
    static bool same(const Held& held, const Thing& thing)
    {
        if constexpr (requires { held.owner_before(thing); }) {
            return !held.owner_before(thing) && !thing.owner_before(held);
        } else {
            return held == thing;
        }
    }

    template <typename Things, typename Thing>
    static bool holds(const Things& things, const Thing& thing)
    {
        return std::ranges::any_of(things, [&thing](const auto& held) { return same(held, thing); });
    }

    std::vector<FunctionCall> m_calls;
    std::conditional_t<std::is_void_v<Made>, std::monostate, std::vector<Made>> m_made;
};

/**
 * @brief Follow on a host the trail a saved state kept for it, leaving out the calls it holds already.
 *
 * @param host  Anything with configure(FunctionCall, apply) and configurations().
 * @param calls As the state wrote them.
 * @param make  Makes the apply of a record, usually with a FunctionTable, or nothing
 *              when it cannot; that record is then left out.
 */
template <typename Host, typename Make>
void follow_trail(Host& host, const std::vector<CallRecord>& calls, const Make& make)
{
    const auto had = host.configurations();
    for (const auto& record : calls) {
        auto call = call_of(record);
        if (std::ranges::find(had, call) != had.end())
            continue;
        if (auto apply = make(record))
            host.configure(std::move(call), *apply);
    }
}

}
