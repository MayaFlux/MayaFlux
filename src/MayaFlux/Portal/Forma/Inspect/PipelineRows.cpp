#include "PipelineRows.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Kakshya/SignalSourceContainer.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma::internal {

namespace {

    std::string capture_said(const Kriya::BufferCapture& capture)
    {
        using Mode = Kriya::BufferCapture::CaptureMode;
        const auto blocks = [&capture] {
            return capture.get_cycle_count() > 1 ? std::format(", {} blocks", capture.get_cycle_count()) : std::string {};
        };
        switch (capture.get_mode()) {
        case Mode::WINDOWED:
            return std::format(", window {}, overlap {:.2g}", capture.get_window_size(), capture.get_overlap_ratio());
        case Mode::CIRCULAR:
            return std::format(", the last {}", capture.get_circular_size());
        case Mode::TRIGGERED:
            return ", on a condition" + blocks();
        default:
            return blocks();
        }
    }

}

std::string operation_said(const Kriya::BufferOperation& operation)
{
    std::string out(Reflect::enum_to_string(operation.get_type()));
    if (const auto* capture = operation.get_capture())
        out += capture_said(*capture);
    if (operation.get_cycle_interval() > 1)
        out += std::format(", every {}", operation.get_cycle_interval());
    return out;
}

size_t add_end(Diagram& diagram, const Kriya::PipelineEnd& end)
{
    return std::visit([&diagram](const auto& held) {
        using Held = typename std::remove_cvref_t<decltype(held)>::element_type;
        Diagram::Box box { .of = held.get() };
        if constexpr (std::same_as<Held, Core::VKImage>) {
            box.name = std::string(Reflect::short_type_name<Held>());
        } else {
            box.name = Reflect::short_dynamic_type_name(*held);
        }
        if constexpr (std::same_as<Held, Buffers::Buffer>) {
            if (const auto audio = std::dynamic_pointer_cast<Buffers::AudioBuffer>(held)) {
                box.values = [weak = std::weak_ptr<const Buffers::AudioBuffer>(audio)] {
                    const auto now = weak.lock();
                    return now ? now->get_data() : std::vector<double> {};
                };
            }
        }
        return diagram.box(std::move(box));
    },
        end);
}

} // namespace MayaFlux::Portal::Forma::internal
