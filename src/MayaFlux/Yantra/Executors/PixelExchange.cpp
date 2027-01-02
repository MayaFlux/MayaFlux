#include "PixelExchange.hpp"

#include "SharedSeries.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/TextureContainer.hpp"
#include "MayaFlux/Portal/Graphics/SamplerForge.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Direction = GpuBufferBinding::Direction;
    using ElementType = GpuBufferBinding::ElementType;

    struct PlaneImagePC {
        uint64_t plane;
        uint32_t width;
        uint32_t height;
        uint32_t out_width;
        uint32_t out_height;
    };

    struct PlanesImagePC {
        uint64_t planes;
        uint32_t width;
        uint32_t height;
        uint32_t count;
        uint32_t reserved;
    };

    template <typename... Args>
    [[noreturn]] void refuse(std::source_location where, std::format_string<Args...> format, Args&&... args)
    {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, where,
            "PixelExchange: {}", std::format(format, std::forward<Args>(args)...));
    }

    /** Whether a sampler gives linear values for what the image holds encoded. */
    [[nodiscard]] bool decodes(const Core::VKImage& image)
    {
        switch (image.get_format()) {
        case vk::Format::eR8G8B8A8Srgb:
        case vk::Format::eB8G8R8A8Srgb:
        case vk::Format::eBc1RgbaSrgbBlock:
        case vk::Format::eBc2SrgbBlock:
        case vk::Format::eBc3SrgbBlock:
        case vk::Format::eBc7SrgbBlock:
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] std::shared_ptr<TextureExecutionContext> plane_drawer(std::string shader, size_t push_bytes, Portal::Graphics::ImageFormat format)
    {
        return std::make_shared<TextureExecutionContext>(
            GpuComputeConfig { .shader_path = std::move(shader), .workgroup_size = { 8, 8, 1 }, .push_constant_size = push_bytes },
            std::vector<GpuBufferBinding> { { .set = 0, .binding = 0, .direction = Direction::OUTPUT, .element_type = ElementType::IMAGE_STORAGE } },
            TextureExecutionContext::OutputMode::IMAGE, format);
    }

}

std::shared_ptr<TextureExecutionContext> make_pixel_planes_context()
{
    return std::make_shared<TextureExecutionContext>(
        GpuComputeConfig { .shader_path = "pixels_to_planes.comp.spv", .workgroup_size = { 8, 8, 1 }, .push_constant_size = sizeof(PixelPlanesPC) },
        Portal::Graphics::ImageFormat::RGBA8, TextureExecutionContext::OutputMode::SCALAR, 1,
        std::vector<GpuBufferBinding> {
            { .set = 0, .binding = pixel_planes_binding, .direction = Direction::INPUT_OUTPUT, .element_type = ElementType::FLOAT32 } });
}

void record_pixel_planes(TextureExecutionContext& context, const std::shared_ptr<Core::VKImage>& image, const PixelPlanesPC& planes)
{
    context.stage_image(image);
    context.set_push_constants(planes);
    context.set_output_dimensions(planes.width, planes.height);
    static_cast<void>(context.dispatch_async({}));
    context.clear_output_dimensions();
}

/** A buffer of planes, which is free again once nothing holds the tensor it was given as. */
struct PixelExchange::Planes {
    std::shared_ptr<TextureExecutionContext> context { make_pixel_planes_context() };
    std::weak_ptr<const void> given;
};

struct PixelExchange::Drawn {
    std::shared_ptr<TextureExecutionContext> one;
    std::shared_ptr<TextureExecutionContext> several;
    std::shared_ptr<Kakshya::TextureContainer> held;
};

PixelExchange::PixelExchange()
    : m_graphics(std::make_shared<GpuDispatchRecorder>(false))
    , m_compute(std::make_shared<GpuDispatchRecorder>(true))
    , m_drawn(std::make_unique<Drawn>())
{
    m_compute->set_host_consumed();
}

PixelExchange::~PixelExchange() = default;

PixelExchange::Planes& PixelExchange::free_planes()
{
    const auto free = std::ranges::find_if(m_planes, [](const auto& planes) { return planes->given.expired(); });
    if (free != m_planes.end()) {
        return **free;
    }
    auto& planes = *m_planes.emplace_back(std::make_unique<Planes>());
    planes.context->set_recording(m_graphics);
    return planes;
}

PixelExchange::Tensor PixelExchange::tensor(const std::shared_ptr<Core::VKImage>& image, const PixelLayout& layout, uint32_t channels)
{
    if (!image) {
        refuse(std::source_location::current(), "there is no image");
    }
    if (channels != 1 && channels != 3) {
        refuse(std::source_location::current(), "a picture is given in 3 channels or in 1, and {} were asked for", channels);
    }
    const Kinesis::Lattice2D cells = pixel_cells(layout, image->get_width(), image->get_height());
    const auto [width, height] = std::pair { cells.resolution.x, cells.resolution.y };
    const size_t floats = channels * cells.cell_count();

    uint32_t flags = uint32_t { PixelPlanesPC::AVERAGED } | uint32_t { PixelPlanesPC::BLACK_OUTSIDE };
    flags |= layout.cubic ? uint32_t { PixelPlanesPC::CUBIC } : 0U;
    flags |= decodes(*image) ? uint32_t { PixelPlanesPC::ENCODED } : 0U;
    flags |= channels == 1 ? uint32_t { PixelPlanesPC::GREY } : 0U;

    auto& planes = free_planes();
    planes.context->ensure_shared_buffer(0, pixel_planes_binding, floats, ElementType::FLOAT32, Portal::Graphics::BufferUsageHint::COMPUTE);
    record_pixel_planes(*planes.context, image,
        { .origin = cells.cell_center({ 0, 0 }) - 0.5F, .pitch = cells.cell_size(), .mean = layout.mean, .width = width, .inverse_deviation = 1.0F / layout.deviation, .height = height,
            .flags = flags });

    planes.context->hand_over_shared(0, pixel_planes_binding, *m_compute);
    const auto piece = m_compute->begin_piece();
    m_compute->push(piece);
    const auto work = std::make_shared<RecordedWork>(m_compute, piece, true);

    const auto slot = planes.context->shared_slot(0, pixel_planes_binding);
    const auto keep = std::make_shared<const std::shared_ptr<const void>>(slot.hold());
    planes.given = keep;
    const auto back = std::make_shared<ReadBack>(slot, 0, floats * sizeof(float), work);

    auto spec = Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 1, channels, height, width }, "pixels");
    spec.axes = { Kakshya::DataDimension::instance(1), Kakshya::DataDimension::channel(channels),
        Kakshya::DataDimension::spatial(height, 'y'), Kakshya::DataDimension::spatial(width, 'x') };
    return Kakshya::TensorContainer::holding(std::move(spec),
        { .address = slot.address(), .keep = keep, .read = [back](std::span<std::byte> destination) { return back->read(destination); }, .work = work->with_values(back) });
}

std::shared_ptr<Kakshya::TextureContainer> PixelExchange::picture(InferenceExecutionContext& context, InferenceGraph::Value value)
{
    const auto made = context.tensor(value);
    if (!made) {
        refuse(std::source_location::current(), "value {} has no result", value.index);
    }
    const auto& shape = made->spec().shape;
    const size_t rank = shape.size();
    const uint64_t count = rank > 2 ? shape[rank - 3] : 0;
    if (count < 1 || count > 4 || made->get_total_elements() != count * shape[rank - 2] * shape[rank - 1]) {
        refuse(std::source_location::current(), "a value of {} is no picture, which is [planes, height, width] of one to four planes",
            TensorKernels::detail::shape_text(shape));
    }
    if (!made->wait()) {
        refuse(std::source_location::current(), "the run that makes value {} failed", value.index);
    }
    const auto height = static_cast<uint32_t>(shape[rank - 2]);
    const auto width = static_cast<uint32_t>(shape[rank - 1]);
    context.hand_over(value, *m_graphics);

    auto& drawer = count == 1 ? m_drawn->one : m_drawn->several;
    if (!drawer) {
        drawer = count == 1 ? plane_drawer("nn_plane_image.comp.spv", sizeof(PlaneImagePC), Portal::Graphics::ImageFormat::R32F)
                            : plane_drawer("planes_to_pixels.comp.spv", sizeof(PlanesImagePC), Portal::Graphics::ImageFormat::RGBA32F);
        drawer->set_recording(m_graphics);
    }
    drawer->prepare_output_image(width, height);
    if (count == 1) {
        drawer->set_push_constants(PlaneImagePC { .plane = made->device_address(), .width = width, .height = height, .out_width = width, .out_height = height });
    } else {
        drawer->set_push_constants(PlanesImagePC { .planes = made->device_address(), .width = width, .height = height, .count = static_cast<uint32_t>(count), .reserved = 0 });
    }
    drawer->set_output_dimensions(width, height);
    static_cast<void>(drawer->dispatch_async({}));
    drawer->clear_output_dimensions();
    const auto image = drawer->get_output_image(0);
    Portal::Graphics::get_command_relay().image_barrier(m_graphics->command(), image->get_image(), image->get_current_layout(), vk::ImageLayout::eShaderReadOnlyOptimal,
        vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eShaderRead, vk::PipelineStageFlagBits2::eComputeShader, vk::PipelineStageFlagBits2::eAllCommands);
    image->set_current_layout(vk::ImageLayout::eShaderReadOnlyOptimal);
    m_graphics->release_after([made] { });
    static_cast<void>(m_graphics->submit());

    m_drawn->held = Kakshya::TextureContainer::holding(image, std::move(m_drawn->held));
    return m_drawn->held;
}

} // namespace MayaFlux::Yantra
