#include "InferenceGraph.hpp"

#include "MayaFlux/Kakshya/Semantic/TensorContainer.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Yantra {

namespace {

    using namespace TensorKernels;
    using Kakshya::DataDimension;
    using Kakshya::TensorDType;
    using Kakshya::TensorSpec;
    using Role = DataDimension::Role;
    using Shape = std::vector<uint64_t>;

    constexpr size_t k_place_alignment = 4;

    [[nodiscard]] constexpr size_t aligned(size_t floats)
    {
        return (floats + k_place_alignment - 1) / k_place_alignment * k_place_alignment;
    }

    [[nodiscard]] std::string text(const Shape& shape)
    {
        return TensorKernels::detail::shape_text(shape);
    }

    [[nodiscard]] Role role_of(const TensorSpec& spec, size_t axis)
    {
        return axis < spec.axes.size() ? spec.axes[axis].role : Role::CUSTOM;
    }

    [[nodiscard]] std::vector<Role> roles_of(const TensorSpec& spec)
    {
        std::vector<Role> roles(spec.rank());
        for (size_t axis = 0; axis < roles.size(); ++axis) {
            roles[axis] = role_of(spec, axis);
        }
        return roles;
    }

    [[nodiscard]] TensorSpec spec_of(Shape shape, const std::vector<Role>& roles)
    {
        auto spec = TensorSpec::contiguous(TensorDType::of<float>(), std::move(shape));
        if (std::ranges::any_of(roles, [](Role role) { return role != Role::CUSTOM; })) {
            for (size_t axis = 0; axis < spec.shape.size(); ++axis) {
                spec.axes.emplace_back(std::string {}, spec.shape[axis], 1, roles[axis]);
            }
            const auto strides = spec.resolved_strides();
            for (size_t axis = 0; axis < strides.size(); ++axis) {
                spec.axes[axis].stride = static_cast<uint64_t>(strides[axis]);
            }
        }
        return spec;
    }

    /** Why a layout cannot be a value of a graph, empty when it can. */
    [[nodiscard]] std::string diagnose_value(const TensorSpec& spec, bool may_be_empty = false)
    {
        if (std::string why = spec.diagnose(); !why.empty()) {
            return why;
        }
        if (spec.dtype != TensorDType::of<float>() || !spec.is_contiguous() || spec.byte_offset != 0) {
            return "a value holds contiguous float32 from the start of its memory";
        }
        const auto count = spec.element_count();
        if (spec.shape.empty() || !count || (*count == 0 && !may_be_empty)) {
            return std::format("the shape {} holds nothing", text(spec.shape));
        }
        if (*count > std::numeric_limits<uint32_t>::max()) {
            return std::format("the shape {} holds more elements than a kernel counts", text(spec.shape));
        }
        return {};
    }

    struct Shaped {
        TensorSpec spec;
        size_t work { 0 };
    };

    using Answer = std::expected<Shaped, std::string>;

    /** The extents before, along and after an axis. */
    struct Split {
        uint64_t outer { 1 };
        uint64_t extent { 1 };
        uint64_t inner { 1 };
    };

    [[nodiscard]] Split split_at(const Shape& shape, size_t axis)
    {
        Split split { .extent = shape[axis] };
        for (size_t i = 0; i < shape.size(); ++i) {
            if (i < axis) {
                split.outer *= shape[i];
            } else if (i > axis) {
                split.inner *= shape[i];
            }
        }
        return split;
    }

    /** What each layer takes and gives. A check that fails leaves its reason in why. */
    class Rules {
    public:
        std::vector<TensorSpec> values;
        std::vector<Shape> weights;
        std::vector<Shape> states;
        std::vector<uint32_t> numbers;

        Answer operator()(const FrameAudio& layer)
        {
            if (!given(1, 1, 0, 0) || !ranked(0, 1)) {
                return refused();
            }
            const uint64_t samples = values[0].shape[0];
            const uint64_t frame = static_cast<uint64_t>(layer.context) + layer.chunk_size;
            if (layer.chunk_size == 0 || layer.pad >= frame) {
                return refuse("needs a chunk size, and a pad shorter than context and chunk");
            }
            if (samples < frame || (samples - layer.context) % layer.chunk_size != 0) {
                return refuse("takes {} samples of context and whole chunks of {}, and was given {}",
                    layer.context, layer.chunk_size, samples);
            }
            return gives({ (samples - layer.context) / layer.chunk_size, 1, frame + layer.pad }, { Role::TIME, Role::CHANNEL, Role::TIME });
        }

        Answer operator()(const Conv1d& layer)
        {
            if (layer.kernel == 0 || layer.stride == 0 || layer.dilation == 0 || layer.c_out == 0) {
                return refuse("needs output channels, a kernel, a stride and a dilation of at least 1");
            }
            if (!given(1, 1, 1, 2) || !ranked(0, 3) || !convolves(layer.activation)
                || !channels(0, 1, layer.c_in) || !weighs(0, { layer.c_out, layer.c_in, layer.kernel }) || !weighs(1, { layer.c_out })) {
                return refused();
            }
            const auto& in = values[0].shape;
            return windowed({ in[0], layer.c_out, conv1d_length(layer, static_cast<uint32_t>(in[2])) });
        }

        Answer operator()(const GroupedConv1d& layer)
        {
            if (layer.groups == 0 || layer.kernel == 0 || layer.stride == 0 || layer.c_out == 0
                || layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0) {
                return refuse("needs output channels, a kernel, a stride, and groups that divide both channel counts");
            }
            if (!given(1, 1, 1, 2) || !ranked(0, 3) || !convolves(layer.activation) || !channels(0, 1, layer.c_in)
                || !weighs(0, { layer.c_out, layer.c_in / layer.groups, layer.kernel }) || !weighs(1, { layer.c_out })) {
                return refused();
            }
            const auto& in = values[0].shape;
            return windowed({ in[0], layer.c_out, grouped_conv1d_length(layer, static_cast<uint32_t>(in[2])) });
        }

        Answer operator()(const Conv2d& layer)
        {
            const auto across = layer.along();
            if (layer.groups == 0 || layer.kernel_h == 0 || layer.kernel_w == 0 || layer.stride == 0 || layer.dilation == 0
                || across.stride == 0 || across.dilation == 0 || layer.c_out == 0 || layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0) {
                return refuse("needs output channels, a kernel, a stride, a dilation, and groups that divide both channel counts");
            }
            if (!given(1, 1, 1, 2) || !ranked(0, 4) || !convolves(layer.activation) || !channels(0, 1, layer.c_in)
                || !weighs(0, { layer.c_out, layer.c_in / layer.groups, layer.kernel_h, layer.kernel_w }) || !weighs(1, { layer.c_out })) {
                return refused();
            }
            const auto& in = values[0].shape;
            return windowed({ in[0], layer.c_out, conv2d_length(layer, layer.kernel_h, static_cast<uint32_t>(in[2])),
                conv2d_length(layer.along(), layer.kernel_w, static_cast<uint32_t>(in[3])) });
        }

        Answer operator()(const Conv3d& layer)
        {
            if (layer.groups == 0 || layer.c_out == 0 || layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0
                || !steps(layer.depth) || !steps(layer.height) || !steps(layer.width)) {
                return refuse("needs output channels, a kernel, a stride, a dilation, and groups that divide both channel counts");
            }
            if (!given(1, 1, 1, 2) || !ranked(0, 5) || !convolves(layer.activation) || !channels(0, 1, layer.c_in)
                || !weighs(0, { layer.c_out, layer.c_in / layer.groups, layer.depth.kernel, layer.height.kernel, layer.width.kernel }) || !weighs(1, { layer.c_out })) {
                return refused();
            }
            Shape shape = values[0].shape;
            shape[1] = layer.c_out;
            return windowed(over_volume(layer, std::move(shape)));
        }

        Answer operator()(const Pool& layer)
        {
            if (!steps(layer.depth) || !steps(layer.height) || !steps(layer.width)) {
                return refuse("needs a kernel, a stride and a dilation of at least 1");
            }
            if (!given(1, 1, 0, 0) || !ranked_from(0, 4) || !channels(0, values[0].rank() - 4, values[0].shape[values[0].rank() - 4])) {
                return refused();
            }
            return windowed(over_volume(layer, values[0].shape));
        }

        Answer operator()(const ConvTranspose& layer)
        {
            const auto runs = [](const ConvTranspose::Axis& axis) { return axis.kernel != 0 && axis.stride != 0 && axis.dilation != 0; };
            if (layer.groups == 0 || layer.c_out == 0 || !runs(layer.width) || !runs(layer.height) || !runs(layer.depth)
                || layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0) {
                return refuse("needs output channels, a kernel, a stride, a dilation, and groups that divide both channel counts");
            }
            const size_t rank = values.empty() ? 0 : values[0].rank();
            const bool sequence = rank == 3;
            Shape taps { layer.c_in, layer.c_out / layer.groups };
            if (rank == 5) {
                taps.push_back(layer.depth.kernel);
            }
            if (!sequence) {
                taps.push_back(layer.height.kernel);
            }
            taps.push_back(layer.width.kernel);
            if (!given(1, 1, 1, 2) || (!sequence && rank != 5 && !ranked(0, 4)) || !channels(0, 1, layer.c_in)
                || !weighs(0, taps) || !weighs(1, { layer.c_out })) {
                return refused();
            }
            Shape shape = values[0].shape;
            shape[1] = layer.c_out;
            if (rank == 5) {
                shape[2] = conv_transpose_length(layer.depth, static_cast<uint32_t>(shape[2]));
            }
            if (!sequence) {
                shape[rank - 2] = conv_transpose_length(layer.height, static_cast<uint32_t>(shape[rank - 2]));
            }
            shape.back() = conv_transpose_length(layer.width, static_cast<uint32_t>(shape.back()));
            return windowed(std::move(shape));
        }

        Answer operator()(const Linear& layer)
        {
            if (layer.out == 0) {
                return refuse("needs output channels");
            }
            if (!given(1, 1, 1, 2) || !ranked_from(0, 2) || !convolves(layer.activation)
                || !channels(0, values[0].rank() - 2, layer.in) || !weighs(0, { layer.out, layer.in }) || !weighs(1, { layer.out })) {
                return refused();
            }
            Shape shape = values[0].shape;
            shape[shape.size() - 2] = layer.out;
            auto roles = roles_of(values[0]);
            return gives(std::move(shape), std::move(roles));
        }

        Answer operator()(const Lstm& layer) { return recurrent(layer.hidden, layer.width, 4, 2, layer.projected); }

        Answer operator()(const Gru& layer) { return recurrent(layer.hidden, layer.width, 3, 1); }

        Answer operator()(const Rnn& layer) { return recurrent(layer.hidden, layer.width, 1, 1); }

        Answer operator()(const Recall& /*layer*/)
        {
            return given(0, 1, 0, 0, 1) ? gives(states[0], std::vector<Role>(states[0].size(), Role::CUSTOM)) : refused();
        }

        Answer operator()(const Retain& /*layer*/)
        {
            return given(1, 1, 0, 0, 1) && shaped(0, states[0]) ? as_given(0) : refused();
        }

        Answer operator()(const Normalize& layer)
        {
            const size_t affine = layer.affine == NormAffine::None ? 0 : 2;
            if (!given(1, 1, affine, affine) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            if (layer.activation != Activation::None && layer.activation != Activation::Gelu) {
                return refuse("applies no activation or GELU");
            }
            const Split split = split_at(values[0].shape, layer.axis);
            const uint64_t width = layer.affine == NormAffine::Outer ? split.outer : split.extent;
            if (affine != 0 && (!weighs(0, { width }) || !weighs(1, { width }))) {
                return refused();
            }
            auto answer = as_given(0);
            answer->work = 2 * split.outer * split.inner;
            return answer;
        }

        Answer operator()(const Rotate& layer)
        {
            if (!given(3, 3, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            const Split split = split_at(values[0].shape, layer.axis);
            if (split.extent % 2 != 0) {
                return refuse("turns pairs from the two halves of an axis, and was given {} entries", split.extent);
            }
            for (size_t i = 1; i < 3; ++i) {
                if (values[i].element_count() != split.extent * split.inner) {
                    return refuse("turns {} by an angle for each entry from axis {} on, and was given {}", text(values[0].shape), layer.axis, text(values[i].shape));
                }
            }
            return as_given(0);
        }

        Answer operator()(const Softmax& layer)
        {
            return given(1, 1, 0, 0) && holds_axis(0, layer.axis) ? as_given(0) : refused();
        }

        Answer operator()(const AttentionScores& layer)
        {
            if (!given(2, 3, 0, 0) || !ranked_from(0, 2)) {
                return refused();
            }
            const auto& q = values[0].shape;
            const auto& k = values[1].shape;
            const size_t wide = q.size() - 2;
            if (layer.heads == 0 || q[wide] % layer.heads != 0) {
                return refuse("needs heads that divide the {} channels of its queries", q[wide]);
            }
            if (k.size() != q.size() || !std::equal(q.begin(), q.end() - 1, k.begin())) {
                return refuse("takes queries and keys that differ only in their last extent, and was given {} and {}", text(q), text(k));
            }
            if (!channels(0, wide, q[wide]) || !channels(1, wide, q[wide])) {
                return refused();
            }
            if (values.size() == 3 && values[2].shape != Shape { k.back() }) {
                return refuse("adds one value to each of its {} keys, and was given {}", k.back(), text(values[2].shape));
            }
            Shape shape(q.begin(), q.end() - 2);
            shape.insert(shape.end(), { layer.heads, q.back(), k.back() });
            auto roles = roles_of(values[0]);
            roles[wide] = Role::CUSTOM;
            roles.push_back(role_of(values[1], k.size() - 1));
            return gives(std::move(shape), std::move(roles));
        }

        Answer operator()(const AttentionMix& /*layer*/)
        {
            if (!given(2, 2, 0, 0) || !ranked_from(0, 3) || !ranked(1, values[0].rank() - 1)) {
                return refused();
            }
            const auto& scores = values[0].shape;
            const auto& v = values[1].shape;
            const size_t wide = v.size() - 2;
            const uint64_t heads = scores[scores.size() - 3];
            if (v.back() != scores.back() || v[wide] % heads != 0 || !std::equal(scores.begin(), scores.end() - 3, v.begin())) {
                return refuse("takes scores [..., heads, queries, keys] and values [..., heads * width, keys], and was given {} and {}",
                    text(scores), text(v));
            }
            if (!channels(1, wide, v[wide])) {
                return refused();
            }
            Shape shape = v;
            shape.back() = scores[scores.size() - 2];
            auto roles = roles_of(values[1]);
            roles.back() = role_of(values[0], scores.size() - 2);
            return gives(std::move(shape), std::move(roles));
        }

        Answer operator()(const DeformAttention& layer)
        {
            if (!given(4, 4, 0, 0)) {
                return refused();
            }
            if (layer.heads == 0 || layer.dim == 0 || layer.queries == 0 || layer.points == 0
                || layer.levels == 0 || layer.levels > deform_levels || layer.cells() == 0) {
                return refuse("needs heads, a width, queries, points and from 1 to {} levels with cells", deform_levels);
            }
            const uint64_t width = static_cast<uint64_t>(layer.heads) * layer.dim;
            const uint64_t places = static_cast<uint64_t>(layer.heads) * layer.levels * layer.points;
            if (!shaped(0, { width, layer.cells() }) || !shaped(1, { 2 * places, layer.queries })
                || !shaped(2, { places, layer.queries }) || !shaped(3, { layer.queries, 2 })) {
                return refused();
            }
            return gives({ width, layer.queries }, { role_of(values[0], 0), role_of(values[1], 1) });
        }

        Answer operator()(const Add& /*layer*/)
        {
            if (!given(2, 2, 0, 0)) {
                return refused();
            }
            if (values[0].shape != values[1].shape) {
                return refuse("takes two values of one shape, and was given {} and {}", text(values[0].shape), text(values[1].shape));
            }
            return as_given(0);
        }

        Answer operator()(const Combine& /*layer*/)
        {
            if (!given(2, 2, 0, 0)) {
                return refused();
            }
            const auto& a = values[0];
            const auto& b = values[1];
            auto pairing = pair_shapes(a.shape, b.shape);
            if (!pairing) {
                return refuse("takes extents that agree or are 1, with at most {} runs of axes that repeat alike, and was given {} and {}",
                    combine_max_axes, text(a.shape), text(b.shape));
            }
            const size_t rank = pairing->shape.size();
            std::vector<Role> roles(rank, Role::CUSTOM);
            for (const auto* value : { &b, &a }) {
                const size_t added = rank - value->rank();
                for (size_t axis = 0; axis < value->rank(); ++axis) {
                    const Role role = role_of(*value, axis);
                    if (value->shape[axis] == pairing->shape[axis + added] && role != Role::CUSTOM) {
                        roles[axis + added] = role;
                    }
                }
            }
            return gives(std::move(pairing->shape), std::move(roles));
        }

        Answer operator()(const Pad& layer)
        {
            if (!given(1, 1, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            Shape shape = values[0].shape;
            const uint64_t extent = shape[layer.axis];
            const uint64_t reach = std::max(layer.before, layer.after);
            if ((layer.edge == PadEdge::Mirror && reach >= extent) || (layer.edge == PadEdge::Wrap && reach > extent)) {
                return refuse("reaches {} past the end of an extent of {}, which has fewer to give", reach, extent);
            }
            shape[layer.axis] = extent + layer.before + layer.after;
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const Map& /*layer*/)
        {
            return given(1, 1, 0, 0) ? as_given(0) : refused();
        }

        Answer operator()(const Reduce& layer)
        {
            using Portal::Graphics::KernelOp;
            if (!given(1, 1, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            if (layer.op != KernelOp::Sum && layer.op != KernelOp::Max && layer.op != KernelOp::Min) {
                return refuse("reduces by Sum, Max or Min");
            }
            Shape shape = values[0].shape;
            auto roles = roles_of(values[0]);
            if (shape.size() == 1) {
                return gives({ 1 }, { Role::CUSTOM });
            }
            shape.erase(shape.begin() + layer.axis);
            roles.erase(roles.begin() + layer.axis);
            return gives(std::move(shape), std::move(roles));
        }

        Answer operator()(const Scan& layer)
        {
            using Portal::Graphics::KernelOp;
            if (!given(1, 1, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            if (layer.op != KernelOp::Sum && layer.op != KernelOp::Multiply && layer.op != KernelOp::Max && layer.op != KernelOp::Min) {
                return refuse("combines by Sum, Multiply, Max or Min");
            }
            if (layer.places && layer.op != KernelOp::Max && layer.op != KernelOp::Min) {
                return refuse("gives the places of a Max or a Min alone");
            }
            auto answer = as_given(0);
            const Split split = split_at(values[0].shape, layer.axis);
            answer->work = scan_work(static_cast<uint32_t>(split.outer), static_cast<uint32_t>(split.extent), static_cast<uint32_t>(split.inner), layer.places);
            return answer;
        }

        Answer operator()(const Fourier& layer)
        {
            if (!given(1, 1, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            Shape shape = values[0].shape;
            auto roles = roles_of(values[0]);
            const bool takes_parts = layer.inverse || layer.complex;
            if (takes_parts && (shape.size() < 2 || shape.back() != 2 || layer.axis + 1 == shape.size())) {
                return refuse("takes complex values whose last axis is their real and imaginary parts, and was given {}", text(shape));
            }
            if (takes_parts) {
                shape.pop_back();
                roles.pop_back();
            }
            const uint64_t points = fourier_points(layer, shape[layer.axis]);
            if (points == 0 || points > (std::has_single_bit(points) ? fourier_most : fourier_any_most)) {
                return refuse("transforms up to {} points, or a power of two of them up to {}, and not {}", fourier_any_most, fourier_most, points);
            }
            const Split split = split_at(shape, layer.axis);
            shape[layer.axis] = takes_parts ? points : points / 2 + 1;
            roles[layer.axis] = layer.inverse ? Role::CUSTOM : Role::FREQUENCY;
            if (!layer.inverse || layer.complex) {
                shape.push_back(2);
                roles.push_back(Role::CUSTOM);
            }
            auto answer = gives(std::move(shape), std::move(roles));
            answer->work = fourier_work(split.outer * split.inner, static_cast<uint32_t>(points));
            return answer;
        }

        Answer operator()(const Magnitude& /*layer*/)
        {
            if (!given(1, 1, 0, 0) || !ranked(0, 3) || !channels(0, 1, values[0].shape[1])) {
                return refused();
            }
            Shape shape = values[0].shape;
            if (shape[1] % 2 != 0) {
                return refuse("takes a real and an imaginary half, and was given {} channels", shape[1]);
            }
            shape[1] /= 2;
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const MaxPool& layer)
        {
            if (!plane(0)) {
                return refused();
            }
            Shape shape = values[0].shape;
            for (size_t axis = shape.size() - 2; axis < shape.size(); ++axis) {
                const uint64_t padded = shape[axis] + 2ULL * layer.pad;
                if (layer.kernel == 0 || layer.stride == 0 || padded < layer.kernel) {
                    return refuse("needs a kernel and a stride of at least 1, and a window that fits {}", text(values[0].shape));
                }
                shape[axis] = (padded - layer.kernel) / layer.stride + 1;
            }
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const PixelShuffle& layer)
        {
            if (!plane(0)) {
                return refused();
            }
            Shape shape = values[0].shape;
            const size_t wide = shape.size() - 3;
            const uint64_t square = static_cast<uint64_t>(layer.factor) * layer.factor;
            if (square == 0 || shape[wide] % square != 0) {
                return refuse("needs a factor whose square divides the {} channels", shape[wide]);
            }
            shape[wide] /= square;
            shape[wide + 1] *= layer.factor;
            shape[wide + 2] *= layer.factor;
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const Resize& layer)
        {
            if (!plane(0)) {
                return refused();
            }
            if (layer.height == 0 || layer.width == 0) {
                return refuse("needs a height and a width");
            }
            Shape shape = values[0].shape;
            shape[shape.size() - 2] = layer.height;
            shape[shape.size() - 1] = layer.width;
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const GridSample& layer)
        {
            const size_t rank = !values.empty() && values[0].rank() == 5 ? 5 : 4;
            if (!given(2, 2, 0, 0) || !ranked(0, rank) || !ranked(1, rank) || !channels(0, 1, values[0].shape[1])) {
                return refused();
            }
            const auto& plane = values[0].shape;
            const auto& places = values[1].shape;
            if (layer.cubic && (layer.nearest || rank == 5)) {
                return refuse("reads by a cubic over planes alone, and not as the nearest at once");
            }
            if (layer.edge == PadEdge::Wrap) {
                return refuse("does not wrap around past its plane");
            }
            if (places[0] != plane[0] || places.back() != rank - 2) {
                return refuse("reads {} at places of [{}, {}height, width, {}], and was given {}", text(plane), plane[0], rank == 5 ? "depth, " : "", rank - 2, text(places));
            }
            Shape shape { plane[0], plane[1] };
            shape.insert(shape.end(), places.begin() + 1, places.end() - 1);
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const Largest& layer)
        {
            if (!given(1, 1, 0, 0)) {
                return refused();
            }
            Shape shape = values[0].shape;
            if (layer.keep == 0 || layer.keep > largest_most || layer.keep > shape.back()) {
                return refuse("keeps from 1 to {} values and no more than the {} there are, and was asked for {}", largest_most, shape.back(), layer.keep);
            }
            shape.back() = layer.keep;
            auto roles = roles_of(values[0]);
            roles.back() = Role::CUSTOM;
            return gives(std::move(shape), std::move(roles));
        }

        Answer operator()(const Sort& layer)
        {
            if (!given(1, 1, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            const Split split = split_at(values[0].shape, layer.axis);
            if (split.extent > sort_most) {
                return refuse("puts up to {} values in order, and was given {}", sort_most, split.extent);
            }
            auto answer = as_given(0);
            answer->work = sort_work(static_cast<uint32_t>(split.outer), static_cast<uint32_t>(split.extent), static_cast<uint32_t>(split.inner));
            return answer;
        }

        Answer operator()(const Gather& layer)
        {
            if (!given(2, 2, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            auto how = pick_shapes(values[0].shape, values[1].shape, layer.axis);
            if (!how) {
                return refuse("takes places with the axes of its values, whose extents agree or are 1 but along axis {}, and was given {} and {}",
                    layer.axis, text(values[0].shape), text(values[1].shape));
            }
            return gives(std::move(how->shape), roles_of(values[0]));
        }

        Answer operator()(const Scatter& layer)
        {
            using Portal::Graphics::KernelOp;
            if (!given(3, 3, 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            if (layer.op && *layer.op != KernelOp::Sum && *layer.op != KernelOp::Multiply && *layer.op != KernelOp::Max && *layer.op != KernelOp::Min) {
                return refuse("joins by Sum, Multiply, Max or Min");
            }
            const auto& over = values[0].shape;
            const auto& places = values[1].shape;
            const auto& source = values[2].shape;
            const auto at = static_cast<std::ptrdiff_t>(layer.axis);
            const auto alike = [&](auto first, auto last) {
                return std::equal(first, last, places.begin() + (first - over.begin())) || std::all_of(places.begin() + (first - over.begin()), places.begin() + (last - over.begin()), [](uint64_t extent) { return extent == 1; });
            };
            const bool lined = places.size() == over.size() && source.size() == over.size() && places[layer.axis] == source[layer.axis]
                && std::equal(over.begin(), over.begin() + at, source.begin()) && std::equal(over.begin() + at + 1, over.end(), source.begin() + at + 1)
                && alike(over.begin(), over.begin() + at) && alike(over.begin() + at + 1, over.end());
            if (!lined) {
                return refuse("writes a source along axis {} of {} at a place for each element or for each along the axis, and was given {} at {}",
                    layer.axis, text(over), text(source), text(places));
            }
            auto answer = as_given(0);
            answer->work = layer.op ? 0 : *values[0].element_count();
            return answer;
        }

        Answer operator()(const Columns& layer)
        {
            const size_t inputs = layer.period != 0 ? 2 : 1;
            if (!given(inputs, inputs, 0, 0) || !shaped(0, { layer.rows, layer.src_columns })
                || (inputs == 2 && !shaped(1, { layer.rows, layer.period }))) {
                return refused();
            }
            if (layer.count == 0 || layer.repeat == 0) {
                return refuse("needs a count and a repeat of at least 1");
            }
            if (layer.dst_offset != 0 || layer.dst_step != 1 || layer.count != layer.dst_columns) {
                return refuse("gives a value of its own, so it has to fill every one of its {} columns", layer.dst_columns);
            }
            const uint64_t last = layer.src_offset + static_cast<uint64_t>((layer.count - 1) / layer.repeat) * layer.src_step;
            if (last >= layer.src_columns) {
                return refuse("reads column {} of {}", last, layer.src_columns);
            }
            return gives({ layer.rows, layer.dst_columns }, { role_of(values[0], 0), role_of(values[0], 1) });
        }

        Answer operator()(const Constant& /*layer*/)
        {
            return given(0, 0, 1, 1) ? gives(weights[0], std::vector<Role>(weights[0].size(), Role::CUSTOM)) : refused();
        }

        Answer operator()(const Lookup& layer)
        {
            if (layer.rows == 0 || layer.width == 0) {
                return refuse("needs rows and a width");
            }
            if (!given(1, 1, 1, 1) || !weighs(0, { layer.rows, layer.width })) {
                return refused();
            }
            Shape shape = values[0].shape;
            auto roles = roles_of(values[0]);
            shape.insert(shape.begin(), layer.width);
            roles.insert(roles.begin(), Role::CHANNEL);
            return gives(std::move(shape), std::move(roles));
        }

        Answer operator()(const Positions& layer)
        {
            return given(1, 1, 0, 0) && holds_axis(0, layer.like)
                ? gives({ values[0].shape[layer.like] }, { role_of(values[0], layer.like) })
                : refused();
        }

        Answer operator()(const Concat& layer)
        {
            if (!given(1, std::numeric_limits<size_t>::max(), 0, 0) || !holds_axis(0, layer.axis)) {
                return refused();
            }
            Shape shape = values[0].shape;
            for (size_t i = 1; i < values.size(); ++i) {
                Shape other = values[i].shape;
                const bool fits = other.size() == shape.size();
                const uint64_t extent = fits ? other[layer.axis] : 0;
                if (fits) {
                    other[layer.axis] = shape[layer.axis];
                }
                if (!fits || other != shape) {
                    return refuse("joins values that differ only along axis {}, and was given {} and {}",
                        layer.axis, text(values[0].shape), text(values[i].shape));
                }
                shape[layer.axis] += extent;
            }
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const Slice& written)
        {
            if (!given(1, 2, 0, 0) || !holds_axis(0, written.axis)) {
                return refused();
            }
            if (numbers.size() > 2 || (!numbers.empty() && written.first != 0) || (numbers.size() == 2 && written.count != 0)) {
                return refuse("is given where it begins and how many it takes, each by its layer or by a number and not by both");
            }
            if (numbers.size() == 2 && numbers[1] == 0) {
                return refuse("is asked for 0 elements by its number");
            }
            const Slice layer = with_numbers(written, numbers);
            uint64_t count = layer.count;
            if (values.size() == 2) {
                if (count != 0) {
                    return refuse("takes a count or a value to be as long as, and was given both");
                }
                if (!holds_axis(1, layer.like)) {
                    return refused();
                }
                count = values[1].shape[layer.like];
            }
            Shape shape = values[0].shape;
            const uint64_t extent = shape[layer.axis];
            const uint64_t first = layer.from_end && layer.first <= extent ? extent - layer.first : layer.first;
            if ((layer.from_end && layer.first > extent) || first >= extent || count > extent - first) {
                return refuse("takes {} from {}{} on, of an extent of {}", count, layer.first, layer.from_end ? " before the end" : "", extent);
            }
            if (layer.leave != 0 && (count != 0 || layer.leave >= extent - first)) {
                return refuse("leaves {} at the end of {}, which takes everything or comes with a count", layer.leave, extent - first);
            }
            shape[layer.axis] = count != 0 ? count : extent - first - layer.leave;
            return gives(std::move(shape), roles_of(values[0]));
        }

        Answer operator()(const Permute& layer)
        {
            if (!given(1, 1, 0, 0)) {
                return refused();
            }
            const size_t rank = values[0].rank();
            std::vector<uint32_t> sorted = layer.order;
            std::ranges::sort(sorted);
            bool every = sorted.size() == rank && rank <= permute_max_axes;
            for (size_t axis = 0; every && axis < rank; ++axis) {
                every = sorted[axis] == axis;
            }
            if (!every) {
                return refuse("names each axis of a value once, up to {} axes, and was given {}", permute_max_axes, text(values[0].shape));
            }
            Shape shape(rank);
            std::vector<Role> roles(rank);
            for (size_t axis = 0; axis < rank; ++axis) {
                shape[axis] = values[0].shape[layer.order[axis]];
                roles[axis] = role_of(values[0], layer.order[axis]);
            }
            return gives(std::move(shape), std::move(roles));
        }

        Answer operator()(const Reshape& layer)
        {
            if (!given(1, 1, 0, 0)) {
                return refused();
            }
            Shape shape = layer.shape;
            for (uint64_t& extent : shape) {
                if (extent >= Reshape::input_extents) {
                    const uint64_t axis = extent - Reshape::input_extents;
                    if (!holds_axis(0, axis)) {
                        return refused();
                    }
                    extent = values[0].shape[axis];
                }
            }
            const Shape asked = shape;
            const uint64_t count = *values[0].element_count();
            const auto open = std::ranges::find(shape, 0U);
            if (open != shape.end()) {
                *open = 1;
                const uint64_t rest = TensorKernels::detail::element_count(shape);
                *open = rest != 0 && count % rest == 0 ? count / rest : 0;
            }
            if (shape.empty() || TensorKernels::detail::element_count(shape) != count) {
                return refuse("cannot give {} elements the shape {}", count, text(asked));
            }
            return Shaped { .spec = with_roles_of(values[0], std::move(shape)) };
        }

        Answer operator()(const InferenceGraph::Custom& layer)
        {
            if (!layer.shape || !layer.stages) {
                return refuse("needs both of its functions");
            }
            auto spec = layer.shape(values);
            if (!spec) {
                return refuse("{}", spec.error());
            }
            if (layer.in_place && (values.empty() || spec->element_count() != values[0].element_count())) {
                return refuse("works in place, so its result holds as many elements as its first input, and {} does not", text(spec->shape));
            }
            return Shaped { .spec = std::move(*spec) };
        }

    private:
        std::string m_why;

        /** A cell with this many gates that keeps this many vectors for each sequence. */
        Answer recurrent(uint64_t hidden, uint64_t given_width, uint64_t gates, uint64_t kept, uint64_t projected = 0)
        {
            if (hidden == 0 || hidden > recurrent_max_hidden) {
                return refuse("needs a hidden width from 1 to {}", recurrent_max_hidden);
            }
            const uint64_t width = given_width == 0 ? hidden : given_width;
            const uint64_t rows = gates * hidden;
            const uint64_t out = projected == 0 ? hidden : projected;
            const size_t matrix = projected == 0 ? 0 : 1;
            if (out > hidden) {
                return refuse("projects its state of {} to no more than that, and was asked for {}", hidden, out);
            }
            if (!given(1, 2, 2 + matrix, 4 + matrix, 1) || !ranked_from(0, 2) || !channels(0, values[0].rank() - 1, width)
                || !weighs(0, { rows, width }) || !weighs(1, { rows, out }) || (matrix != 0 && !weighs(weights.size() - 1, { out, hidden }))) {
                return refused();
            }
            const size_t biases = weights.size() - 2 - matrix;
            if (biases == 2 && (!weighs(2, { rows }) || !weighs(3, { rows }))) {
                return refused();
            }
            if (biases == 1) {
                return refuse("takes a bias for its input and one for its state, or neither");
            }
            Shape shape = values[0].shape;
            Shape state(shape.begin(), shape.end() - 2);
            state.insert(state.end(), { kept, hidden });
            if (states[0] != state) {
                return refuse("keeps a state of {} and was given one of {}", text(state), text(states[0]));
            }
            if (values.size() == 2 && values[1].shape != state) {
                return refuse("starts from a value of {} and was given {}", text(state), text(values[1].shape));
            }
            shape.back() = out;
            return gives(std::move(shape), roles_of(values[0]));
        }

        static bool steps(const Conv3d::Axis& axis) { return axis.kernel != 0 && axis.stride != 0 && axis.dilation != 0; }

        /** The last three extents after the windows of a layer. */
        template <typename Layer>
        static Shape over_volume(const Layer& layer, Shape shape)
        {
            size_t axis = shape.size() - 3;
            for (const auto* along : { &layer.depth, &layer.height, &layer.width }) {
                bool rounds_up = false;
                if constexpr (std::same_as<Layer, Pool>) {
                    rounds_up = layer.rounds_up;
                }
                shape[axis] = window_length(*along, static_cast<uint32_t>(shape[axis]), rounds_up);
                ++axis;
            }
            return shape;
        }

        template <typename... Args>
        Answer refuse(std::format_string<Args...> format, Args&&... args)
        {
            return std::unexpected(std::format(format, std::forward<Args>(args)...));
        }

        Answer refused() { return std::unexpected(std::move(m_why)); }

        static Answer gives(Shape shape, std::vector<Role> roles)
        {
            return Shaped { .spec = spec_of(std::move(shape), roles) };
        }

        [[nodiscard]] Answer as_given(size_t value) const
        {
            return gives(values[value].shape, roles_of(values[value]));
        }

        Answer windowed(Shape shape)
        {
            if (std::ranges::find(shape, 0U) != shape.end()) {
                return refuse("has a window that does not fit {}", text(values[0].shape));
            }
            return gives(std::move(shape), roles_of(values[0]));
        }

        template <typename... Args>
        bool fails(std::format_string<Args...> format, Args&&... args)
        {
            m_why = std::format(format, std::forward<Args>(args)...);
            return false;
        }

        bool given(size_t fewest, size_t most, size_t fewest_weights, size_t most_weights, size_t kept_states = 0)
        {
            if (values.size() < fewest || values.size() > most) {
                return fails("takes {} values and was given {}", fewest, values.size());
            }
            if (weights.size() < fewest_weights || weights.size() > most_weights) {
                return fails("takes {} weights and was given {}", fewest_weights, weights.size());
            }
            if (states.size() != kept_states) {
                return fails("keeps {} states and was given {}", kept_states, states.size());
            }
            return true;
        }

        bool ranked(size_t value, size_t rank)
        {
            return values[value].rank() == rank
                || fails("takes a value of {} axes and was given {}", rank, text(values[value].shape));
        }

        bool ranked_from(size_t value, size_t rank)
        {
            return values[value].rank() >= rank
                || fails("takes a value of at least {} axes and was given {}", rank, text(values[value].shape));
        }

        bool shaped(size_t value, const Shape& shape)
        {
            return values[value].shape == shape
                || fails("takes a value of {} and was given {}", text(shape), text(values[value].shape));
        }

        bool holds_axis(size_t value, size_t axis)
        {
            return axis < values[value].rank() || fails("works along axis {} of {}", axis, text(values[value].shape));
        }

        bool channels(size_t value, size_t axis, uint64_t count)
        {
            const auto& spec = values[value];
            if (spec.shape[axis] != count) {
                return fails("takes {} channels on axis {} and was given {}", count, axis, text(spec.shape));
            }
            const Role role = role_of(spec, axis);
            return role == Role::CHANNEL || role == Role::CUSTOM
                || fails("takes channels on axis {}, and that axis of {} is {}", axis, text(spec.shape), Reflect::enum_to_string(role));
        }

        bool plane(size_t value)
        {
            return given(1, 1, 0, 0) && ranked_from(value, 3)
                && channels(value, values[value].rank() - 3, values[value].shape[values[value].rank() - 3]);
        }

        bool weighs(size_t weight, const Shape& shape)
        {
            return weight >= weights.size() || weights[weight] == shape
                || fails("takes {} as weight {} and was given {}", text(shape), weight, text(weights[weight]));
        }

        bool convolves(Activation activation)
        {
            return activation <= Activation::Gelu || fails("applies no activation, ReLU, sigmoid or GELU");
        }
    };

    [[nodiscard]] std::string_view layer_name(const InferenceGraph::Layer& layer)
    {
        return std::visit([]<typename T>(const T&) { return Reflect::short_type_name<T>(); }, layer);
    }

    /** Whether a layer's kernel may write its result over an input with as many elements. */
    [[nodiscard]] bool overwrites(const InferenceGraph::Layer& layer)
    {
        return std::holds_alternative<Softmax>(layer) || std::holds_alternative<Normalize>(layer)
            || std::holds_alternative<Add>(layer) || std::holds_alternative<Combine>(layer) || std::holds_alternative<Map>(layer);
    }

    [[nodiscard]] bool works_in_place(const InferenceGraph::Layer& layer)
    {
        const auto* custom = std::get_if<InferenceGraph::Custom>(&layer);
        return std::holds_alternative<Softmax>(layer) || std::holds_alternative<Scatter>(layer) || (custom && custom->in_place);
    }

    /** The scratch buffer while the steps are walked: what is taken now, in order of offset, and the most ever taken. */
    class Scratch {
    public:
        size_t take(size_t floats)
        {
            const size_t size = aligned(std::max<size_t>(floats, 1));
            size_t offset = 0;
            auto at = m_taken.begin();
            for (; at != m_taken.end() && at->first < offset + size; ++at) {
                offset = at->first + at->second;
            }
            m_taken.emplace(offset, size);
            m_most = std::max(m_most, offset + size);
            return offset;
        }

        void give_back(size_t offset) { m_taken.erase(offset); }

        [[nodiscard]] size_t most() const noexcept { return m_most; }

    private:
        std::map<size_t, size_t> m_taken;
        size_t m_most { 0 };
    };

    using Steps = std::vector<InferenceGraph::Step>;
    using Home = InferencePlan::Home;

    /** Floats a weight has to begin at a multiple of to be read as a value, which is the 16 bytes kernels load at. */
    constexpr size_t weight_alignment = 4;

    /** A Reshape records nothing, as its value lies where its input does, and neither does a Constant or a Recall read where its weight or state is. */
    [[nodiscard]] bool is_view(const InferenceGraph::Step& step, const InferencePlan& plan)
    {
        return std::holds_alternative<Reshape>(step.layer) || plan.places[step.result.index].home == Home::Weight
            || (std::holds_alternative<Recall>(step.layer) && plan.places[step.result.index].home == Home::State);
    }

    /**
     * For each value the state whose memory it may come to lie in: what a Recall gives, and what steps that work in
     * place make of it, one after another.
     */
    [[nodiscard]] std::map<uint32_t, uint32_t> states_behind(const Steps& steps, const InferencePlan& plan)
    {
        std::map<uint32_t, uint32_t> behind;
        for (const auto& step : steps) {
            const uint32_t result = step.result.index;
            if (std::holds_alternative<Recall>(step.layer)) {
                behind.emplace(result, step.states.front().index);
            } else if (works_in_place(step.layer) && !step.from.empty()) {
                if (const auto from = behind.find(plan.places[step.from.front().index].root); from != behind.end()) {
                    behind.emplace(result, from->second);
                }
            }
        }
        return behind;
    }

    /**
     * The states that can be read and changed where they lie. One Recall gives such a state and a later Retain ends its
     * use: nothing reads what was in it after that, and no other state takes its next value from there.
     */
    [[nodiscard]] std::vector<uint8_t> states_in_place(const Steps& steps, const InferencePlan& plan, const std::map<uint32_t, uint32_t>& behind)
    {
        std::vector<uint8_t> can(plan.states.size(), 1);
        std::vector<uint32_t> recalls(plan.states.size(), 0);
        std::vector<uint8_t> ended(plan.states.size(), 0);
        for (const auto& step : steps) {
            for (const auto value : step.from) {
                if (const auto from = behind.find(plan.places[value.index].root); from != behind.end()) {
                    const bool its_own = std::holds_alternative<Retain>(step.layer) && step.states.front().index == from->second;
                    if (ended[from->second] || (std::holds_alternative<Retain>(step.layer) && !its_own)) {
                        can[from->second] = 0;
                    }
                }
            }
            for (const auto state : step.states) {
                if (std::holds_alternative<Retain>(step.layer)) {
                    can[state.index] = ended[state.index] ? 0 : can[state.index];
                    ended[state.index] = 1;
                } else if (!std::holds_alternative<Recall>(step.layer) || ended[state.index] || ++recalls[state.index] > 1) {
                    can[state.index] = 0;
                }
            }
        }
        for (size_t state = 0; state < can.size(); ++state) {
            can[state] = can[state] && ended[state];
        }
        return can;
    }

    /** What a step reads, the count that limits it among them. */
    [[nodiscard]] std::vector<InferenceGraph::Value> read_by(const InferenceGraph::Step& step)
    {
        auto read = step.from;
        if (step.limit) {
            read.push_back(step.limit->count);
        }
        return read;
    }

    [[nodiscard]] std::vector<uint32_t> counted_from_zero(size_t count)
    {
        std::vector<uint32_t> out(count);
        std::iota(out.begin(), out.end(), 0U);
        return out;
    }

    /**
     * For each step the earlier ones it waits for: what makes its inputs, what last touched its state, and, where it
     * changes its input in place, what else reads that.
     */
    [[nodiscard]] std::vector<std::vector<uint32_t>> needed_before(const Steps& steps, const InferencePlan& plan)
    {
        std::vector<std::vector<uint32_t>> after(steps.size());
        std::map<uint32_t, uint32_t> maker;
        std::map<uint32_t, uint32_t> touched;
        std::map<uint32_t, std::vector<uint32_t>> readers;
        const auto behind = states_behind(steps, plan);
        for (uint32_t i = 0; i < steps.size(); ++i) {
            const auto& step = steps[i];
            if (std::holds_alternative<Retain>(step.layer)) {
                for (const auto& [value, state] : behind) {
                    if (state == step.states.front().index) {
                        const auto& others = readers[value];
                        after[i].insert(after[i].end(), others.begin(), others.end());
                    }
                }
            }
            for (const auto value : read_by(step)) {
                if (const auto made = maker.find(value.index); made != maker.end()) {
                    after[i].push_back(made->second);
                }
            }
            for (const auto state : step.states) {
                if (const auto before = touched.find(state.index); before != touched.end()) {
                    after[i].push_back(before->second);
                }
                touched[state.index] = i;
            }
            if (works_in_place(step.layer)) {
                const auto& others = readers[plan.places[step.from.front().index].root];
                after[i].insert(after[i].end(), others.begin(), others.end());
            }
            maker[step.result.index] = i;
            if (!is_view(step, plan)) {
                for (const auto value : read_by(step)) {
                    readers[plan.places[value.index].root].push_back(i);
                }
            }
        }
        return after;
    }

    /** The first group each step can be in. */
    [[nodiscard]] std::vector<uint32_t> as_soon_as_possible(const Steps& steps, const InferencePlan& plan, const std::vector<std::vector<uint32_t>>& after)
    {
        std::vector<uint32_t> group(steps.size(), 0);
        for (size_t i = 0; i < steps.size(); ++i) {
            for (const uint32_t before : after[i]) {
                group[i] = std::max(group[i], group[before] + (is_view(steps[before], plan) ? 0U : 1U));
            }
        }
        return group;
    }

    /** The last group each step can be in with no more of them, so that few values wait to be read. */
    [[nodiscard]] std::vector<uint32_t> as_late_as_possible(const Steps& steps, const InferencePlan& plan, const std::vector<std::vector<uint32_t>>& after)
    {
        auto group = as_soon_as_possible(steps, plan, after);
        const uint32_t last = group.empty() ? 0U : std::ranges::max(group);
        std::ranges::fill(group, last);
        for (size_t i = steps.size(); i-- > 0;) {
            for (const uint32_t before : after[i]) {
                group[before] = std::min(group[before], group[i] - (is_view(steps[before], plan) ? 0U : 1U));
            }
        }
        return group;
    }

    /** The steps in the order they were added, a new group wherever one waits for another of its own. */
    [[nodiscard]] std::vector<uint32_t> in_step(const Steps& steps, const InferencePlan& plan, const std::vector<std::vector<uint32_t>>& after)
    {
        std::vector<uint32_t> group(steps.size(), 0);
        uint32_t now = 0;
        for (size_t i = 0; i < steps.size(); ++i) {
            for (const uint32_t before : after[i]) {
                now = std::max(now, group[before] + (is_view(steps[before], plan) ? 0U : 1U));
            }
            group[i] = now;
        }
        return group;
    }

    /**
     * Places for every value when the steps run in these groups. What a group reads and writes stays apart from what
     * its other steps write: a result takes the memory of an input only where no other step of the group reads that.
     */
    [[nodiscard]] InferencePlan lay_out(const Steps& steps, const InferencePlan& shapes, const std::vector<size_t>& work, const std::vector<uint32_t>& groups)
    {
        InferencePlan plan = shapes;
        plan.order = counted_from_zero(steps.size());
        std::ranges::stable_sort(plan.order, {}, [&](uint32_t step) { return groups[step]; });
        const auto root_of = [&](InferenceGraph::Value value) { return shapes.places[value.index].root; };

        std::vector<uint32_t> last(shapes.places.size(), 0);
        for (size_t i = 0; i < steps.size(); ++i) {
            plan.steps[i].group = groups[i];
            last[root_of(steps[i].result)] = std::max(last[root_of(steps[i].result)], groups[i]);
            for (const auto value : read_by(steps[i])) {
                last[root_of(value)] = std::max(last[root_of(value)], groups[i]);
            }
        }

        Scratch scratch;
        for (size_t begin = 0, end = 0; begin < plan.order.size(); begin = end) {
            const uint32_t group = groups[plan.order[begin]];
            while (end < plan.order.size() && groups[plan.order[end]] == group) {
                ++end;
            }
            const auto together = std::span(plan.order).subspan(begin, end - begin);

            std::vector<uint32_t> ending;
            std::map<uint32_t, uint32_t> readers;
            for (const uint32_t i : together) {
                std::vector<uint32_t> read;
                for (const auto value : read_by(steps[i])) {
                    const uint32_t root = root_of(value);
                    if (plan.places[root].home == Home::Scratch && last[root] == group && std::ranges::find(ending, root) == ending.end()) {
                        ending.push_back(root);
                    }
                    if (!is_view(steps[i], shapes) && std::ranges::find(read, root) == read.end()) {
                        read.push_back(root);
                        ++readers[root];
                    }
                }
            }

            std::vector<size_t> worked;
            for (const uint32_t i : together) {
                const auto& step = steps[i];
                const uint32_t result = step.result.index;
                auto& place = plan.places[result];
                if (place.root == result) {
                    const bool in_place = works_in_place(step.layer);
                    const uint32_t first = step.from.empty() ? result : root_of(step.from.front());
                    const bool reads_one = std::ranges::count_if(step.from, [&](auto value) { return root_of(value) == first; }) == 1;
                    const auto room = std::ranges::find_if(ending, [&](uint32_t root) {
                        const bool reads = std::ranges::any_of(step.from, [&](auto value) { return root_of(value) == root; });
                        return reads && readers[root] == 1
                            && (in_place ? reads_one && root == first : shapes.values[root].element_count() == shapes.values[result].element_count());
                    });
                    const bool in_state = in_place && place.home == Home::Scratch && plan.places[first].home == Home::State
                        && reads_one && last[first] == group && readers[first] == 1;
                    const bool over = in_state || ((in_place || overwrites(step.layer)) && place.home == Home::Scratch && room != ending.end());
                    if (in_state) {
                        place.home = Home::State;
                        place.state = plan.places[first].state;
                    } else if (over) {
                        place.offset = plan.places[*room].offset;
                        ending.erase(room);
                    } else if (place.home == Home::Scratch) {
                        place.offset = scratch.take(*shapes.values[result].element_count());
                    }
                    plan.steps[i].copies_input = in_place && !over;
                    if (last[result] == group && place.home == Home::Scratch) {
                        ending.push_back(result);
                    }
                }
                if (work[i] > 0) {
                    plan.steps[i].work = worked.emplace_back(scratch.take(work[i]));
                }
            }
            for (const size_t offset : worked) {
                scratch.give_back(offset);
            }
            for (const uint32_t root : ending) {
                scratch.give_back(plan.places[root].offset);
            }
        }
        plan.scratch = scratch.most();
        return plan;
    }

}

TensorSpec with_roles_of(const TensorSpec& of, std::vector<uint64_t> shape)
{
    std::vector<std::pair<uint64_t, Role>> held;
    for (size_t axis = 0; axis < of.rank(); ++axis) {
        if (of.shape[axis] != 1) {
            held.emplace_back(of.shape[axis], role_of(of, axis));
        }
    }
    std::vector<Role> roles(shape.size(), Role::CUSTOM);
    size_t next = 0;
    for (size_t axis = 0; axis < shape.size(); ++axis) {
        if (shape[axis] == 1) {
            continue;
        }
        if (next == held.size() || held[next].first != shape[axis]) {
            return spec_of(std::move(shape), {});
        }
        roles[axis] = held[next++].second;
    }
    return spec_of(std::move(shape), roles);
}

InferenceGraph::Value InferenceGraph::input(TensorSpec spec)
{
    m_input_specs.push_back(std::move(spec));
    return m_inputs.emplace_back(Value { m_values++ });
}

InferenceGraph::Weight InferenceGraph::weight(TensorRequirement tensor)
{
    Shape shape = tensor.shape;
    m_weights.push_back({ .from = std::move(tensor), .shape = std::move(shape) });
    return { static_cast<uint32_t>(m_weights.size() - 1) };
}

InferenceGraph::Weight InferenceGraph::weight(Kakshya::TensorData values)
{
    Shape shape = values.spec().shape;
    m_weights.push_back({ .from = std::make_shared<const Kakshya::TensorData>(std::move(values)), .shape = std::move(shape) });
    return { static_cast<uint32_t>(m_weights.size() - 1) };
}

InferenceGraph::Weight InferenceGraph::weight(std::shared_ptr<Kakshya::TensorContainer> held)
{
    if (!held || !held->is_held() || held->spec().dtype != TensorDType::of<float>()) {
        TensorKernels::detail::refuse("InferenceGraph: a weight given as a tensor container is float32 held on the device");
    }
    Shape shape = held->spec().shape;
    m_weights.push_back({ .from = std::move(held), .shape = std::move(shape) });
    return { static_cast<uint32_t>(m_weights.size() - 1) };
}

InferenceGraph::Weight InferenceGraph::part(Weight of, size_t first, std::vector<uint64_t> shape)
{
    m_weights.push_back({ .from = Part { .of = of, .first = first }, .shape = std::move(shape) });
    return { static_cast<uint32_t>(m_weights.size() - 1) };
}

InferenceGraph::State InferenceGraph::state(std::vector<uint64_t> shape, StateUse use, float start)
{
    const auto open = std::ranges::find(shape, 0U);
    const bool one = use == StateUse::Carried && std::ranges::count(shape, 0U) == 1;
    if (open != shape.end() && !one && (use == StateUse::Carried || shape.end() - open < 3)) {
        TensorKernels::detail::refuse("InferenceGraph: a state that is carried varies along one axis, and one that every run starts from zero follows its input in those ahead of its last two");
    }
    m_starts.push_back(start);
    m_start_weights.emplace_back();
    m_states.push_back(std::move(shape));
    const State made { static_cast<uint32_t>(m_states.size() - 1) };
    if (use == StateUse::Fresh) {
        m_fresh.push_back(made);
    }
    return made;
}

InferenceGraph::State InferenceGraph::state_from(Weight start)
{
    const State made = state(m_weights.at(start.index).shape);
    m_start_weights.back() = start;
    return made;
}

void InferenceGraph::carry(Value input, Value next, float start, std::optional<Value> rows)
{
    const auto refuse = [](std::string_view why) { TensorKernels::detail::refuse(std::format("InferenceGraph: {}", why)); };
    const auto at = std::ranges::find(m_inputs, input.index, &Value::index);
    if (at == m_inputs.end()) {
        refuse(std::format("value {} is carried from run to run in place of an input, and is not one", input.index));
    }
    if (m_streamed) {
        refuse("carry an input before the stream is declared");
    }
    const auto position = at - m_inputs.begin();
    Shape shape = m_input_specs[static_cast<size_t>(position)].shape;
    if (std::ranges::count(shape, 0U) > 1) {
        refuse(std::format("an input of {} cannot be carried, as only one extent of it may vary", text(shape)));
    }
    if (rows && (rows->index == input.index || !std::ranges::contains(m_inputs, rows->index, &Value::index) || shape.empty() || shape.front() != 0)) {
        refuse("a carried input takes its rows from another input, and only where its first extent may vary");
    }

    m_inputs.erase(at);
    m_input_specs.erase(m_input_specs.begin() + position);
    const State kept = state(std::move(shape), StateUse::Carried, start);
    const auto before = std::ranges::find_if(m_steps, [&](const Step& step) { return step.result.index > input.index; });
    m_steps.insert(before, { .layer = Recall {}, .from = rows ? std::vector { *rows } : std::vector<Value> {}, .weights = {}, .states = { kept }, .numbers = {}, .result = input });
    static_cast<void>(add(Retain {}, { next }, {}, { kept }));
}

std::optional<size_t> InferenceGraph::grows_along(State state) const
{
    const Shape& shape = m_states.at(state.index);
    const auto open = std::ranges::find(shape, 0U);
    if (open == shape.end() || std::ranges::contains(m_fresh, state.index, &State::index)) {
        return std::nullopt;
    }
    const bool follows = std::ranges::any_of(m_steps, [&](const Step& step) {
        return std::holds_alternative<Recall>(step.layer) && !step.from.empty() && step.states.front().index == state.index;
    });
    return follows ? std::nullopt : std::optional(static_cast<size_t>(open - shape.begin()));
}

InferenceGraph::Number InferenceGraph::number() { return { m_numbers++ }; }

void InferenceGraph::stream(Value input, Stream settings)
{
    const StreamedInput::Along one { .input = input, .settings = settings };
    stream(std::span(&one, 1));
}

void InferenceGraph::stream(std::span<const StreamedInput::Along> inputs)
{
    const auto refuse = [](const std::string& why) { TensorKernels::detail::refuse(std::format("InferenceGraph: a stream {}", why)); };

    if (m_streamed) {
        refuse("is declared already");
    }
    if (inputs.empty()) {
        refuse("is an input, and none is named");
    }
    const bool carries = m_states.size() > m_fresh.size();
    std::vector<StreamedInput::Along> named(inputs.begin(), inputs.end());
    std::vector<size_t> positions;
    size_t whole_inputs = 0;
    for (auto& [input, settings] : named) {
        const auto at = std::ranges::find(m_inputs, input.index, &Value::index);
        if (at == m_inputs.end()) {
            refuse(std::format("is an input, and value {} is not", input.index));
        }
        const auto position = static_cast<size_t>(at - m_inputs.begin());
        if (std::ranges::contains(positions, position)) {
            refuse(std::format("is named once, and input {} is twice", position));
        }
        positions.push_back(position);
        const uint64_t window = uint64_t { settings.before } + settings.after;
        if (settings.hop_size == 0 || settings.max_results == 0 || window == 0) {
            refuse("needs a hop_size, a max_results, and samples before or after");
        }
        if (carries && settings.context > 0) {
            refuse("with context runs results again, and the state this graph carries would go through them twice");
        }
        if (!m_fresh.empty() && settings.context == 0) {
            refuse("without context needs its state carried, and this graph starts some from zero on every run");
        }
        if (settings.context != named.front().settings.context) {
            refuse("has one context for all its inputs, as it is counted in results");
        }

        const Shape& declared = m_input_specs[position].shape;
        const auto open = std::ranges::find(declared, 0U);
        const auto several = [](uint64_t extent) { return extent != 1; };
        if (std::ranges::count(declared, 0U) > 1) {
            refuse(std::format("varies in length alone, and the input is {}", text(declared)));
        }
        if (open != declared.end()) {
            const auto axis = static_cast<uint32_t>(open - declared.begin());
            if (settings.axis.value_or(axis) != axis) {
                refuse(std::format("goes along the axis whose length is free, and axis {} of {} is not", *settings.axis, text(declared)));
            }
            settings.axis = axis;
            continue;
        }
        if (!settings.axis) {
            if (std::ranges::count_if(declared, several) > 1) {
                refuse(std::format("over an input of the fixed shape {} has to say which axis it goes along", text(declared)));
            }
            settings.axis = static_cast<uint32_t>(std::ranges::find_if(declared, several) - declared.begin()) % static_cast<uint32_t>(declared.size());
        }
        if (*settings.axis >= declared.size() || settings.context > 0 || declared[*settings.axis] != window) {
            refuse(std::format("over an input of the fixed shape {} has no context and reads all of it for each result", text(declared)));
        }
        ++whole_inputs;
    }
    if (whole_inputs > 0) {
        if (whole_inputs != named.size()) {
            refuse("is over inputs that all leave their length free or that are all of a fixed shape");
        }
        std::ranges::for_each(named, [](auto& along) { along.settings.max_results = 1; });
        StreamedInput streamed { .input = named.front().input, .settings = named.front().settings, .beside = { named.begin() + 1, named.end() }, .cuts = {}, .results = {} };
        if (const auto whole = this->plan(m_input_specs, std::vector<uint32_t>(m_numbers, 1U))) {
            for (const auto& list : { m_outputs, m_kept }) {
                for (const Value value : list) {
                    streamed.results.push_back({ .value = value, .axis = 0, .shape = whole->values[value.index].shape });
                }
            }
        }
        m_streamed = std::move(streamed);
        return;
    }

    const Stream settings = named.front().settings;
    const uint64_t results = 2 * uint64_t { settings.context } + 1;
    const std::vector<uint32_t> ones(m_numbers, 1U);
    const auto plan_for = [&](uint64_t count) {
        auto specs = m_input_specs;
        for (size_t i = 0; i < named.size(); ++i) {
            const Stream& along = named[i].settings;
            auto shape = m_input_specs[positions[i]].shape;
            shape[*along.axis] = uint64_t { along.before } + along.after + (count - 1) * along.hop_size;
            specs[positions[i]] = spec_of(std::move(shape), {});
        }
        auto plan = this->plan(specs, ones);
        if (!plan) {
            refuse(std::format("does not run over {} results: {}", count, plan.error()));
        }
        return std::move(*plan);
    };
    const auto some = plan_for(results);
    const auto more = plan_for(results + 1);

    struct Growing {
        uint32_t axis {};
        uint32_t size {};
        Shape one;
    };
    std::map<uint32_t, Growing> growing;
    for (const auto& list : { m_outputs, m_kept }) {
        for (const Value value : list) {
            const Shape& less = some.values[value.index].shape;
            const Shape& grown = more.values[value.index].shape;
            if (less == grown) {
                continue;
            }
            const auto axis = static_cast<size_t>(std::ranges::mismatch(less, grown).in1 - less.begin());
            auto expected = less;
            const bool follows = less.size() == grown.size() && grown[axis] > less[axis] && less[axis] == results * (grown[axis] - less[axis]);
            if (follows) {
                expected[axis] = grown[axis];
            }
            if (!follows || expected != grown) {
                refuse(std::format("of these settings does not describe value {}, which is {} over {} results and {} over {}",
                    value.index, text(less), results, text(grown), results + 1));
            }
            auto one = less;
            one[axis] = grown[axis] - less[axis];
            growing[value.index] = { .axis = static_cast<uint32_t>(axis), .size = static_cast<uint32_t>(one[axis]), .one = std::move(one) };
        }
    }
    if (growing.empty()) {
        refuse("gives results as it goes on, and nothing this graph gives grows with its input");
    }

    StreamedInput streamed { .input = named.front().input, .settings = settings, .beside = { named.begin() + 1, named.end() }, .cuts = {}, .results = {} };
    if (settings.context > 0) {
        std::map<uint32_t, Value> left;
        for (const auto& [value, grows] : growing) {
            auto cut = std::ranges::find(streamed.cuts, grows.size, &StreamedInput::Cut::size);
            if (cut == streamed.cuts.end()) {
                const Number first = number();
                const Number count = number();
                cut = streamed.cuts.insert(cut, { .size = grows.size, .first = first, .count = count });
            }
            left[value] = add(Slice { .axis = grows.axis }, { Value { value } }, { cut->first, cut->count });
        }
        for (auto* list : { &m_outputs, &m_kept }) {
            for (Value& value : *list) {
                if (const auto found = left.find(value.index); found != left.end()) {
                    value = found->second;
                }
            }
        }
        for (auto& [name, value] : m_names) {
            if (const auto found = left.find(value.index); found != left.end()) {
                value = found->second;
            }
        }
        for (auto& [value, grows] : growing) {
            streamed.results.push_back({ .value = left.at(value), .axis = grows.axis, .shape = std::move(grows.one) });
        }
    } else {
        for (auto& [value, grows] : growing) {
            streamed.results.push_back({ .value = { value }, .axis = grows.axis, .shape = std::move(grows.one) });
        }
    }
    m_streamed = std::move(streamed);
}

InferenceGraph::Value InferenceGraph::add(
    Layer layer, std::vector<Value> from, std::vector<Weight> weights, std::vector<State> states, std::vector<Number> numbers)
{
    const Value result { m_values++ };
    m_steps.push_back({ .layer = std::move(layer), .from = std::move(from), .weights = std::move(weights), .states = std::move(states), .numbers = std::move(numbers), .result = result });
    return result;
}

void InferenceGraph::limit(Value of, Value count, uint32_t axis)
{
    const auto step = std::ranges::find(m_steps, of.index, [](const Step& made) { return made.result.index; });
    if (step == m_steps.end()) {
        TensorKernels::detail::refuse(std::format("InferenceGraph: value {} is no step's result, so there is nothing to compute less of", of.index));
    }
    const bool before = std::ranges::contains(m_inputs, count.index, &Value::index)
        || std::any_of(m_steps.begin(), step, [&](const Step& made) { return made.result.index == count.index; });
    if (!before) {
        TensorKernels::detail::refuse(std::format("InferenceGraph: the count, value {}, is not made before the value {} it limits", count.index, of.index));
    }
    step->limit = Step::Limit { .count = count, .axis = axis };
}

void InferenceGraph::release_values()
{
    for (auto& weight : m_weights) {
        if (auto* values = std::get_if<std::shared_ptr<const Kakshya::TensorData>>(&weight.from)) {
            values->reset();
        }
    }
}

void InferenceGraph::keep(Value value) { m_kept.push_back(value); }

void InferenceGraph::output(Value value) { m_outputs.push_back(value); }

void InferenceGraph::name(Value value, std::string name)
{
    if (!std::ranges::contains(m_kept, value.index, &Value::index)) {
        keep(value);
    }
    m_names.emplace_back(std::move(name), value);
}

std::vector<InferenceGraph::Value> InferenceGraph::named(std::string_view name) const
{
    std::vector<Value> out;
    for (const auto& [given, value] : m_names) {
        if (given == name) {
            out.push_back(value);
        }
    }
    return out;
}

void InferenceGraph::drop_unread()
{
    std::vector<uint8_t> read(m_values, 0);
    for (const auto& list : { m_outputs, m_kept }) {
        for (const Value value : list) {
            read.at(value.index) = 1;
        }
    }
    std::vector<uint8_t> weighs(m_weights.size(), 0);
    std::vector<uint8_t> stays(m_steps.size(), 0);
    for (size_t i = m_steps.size(); i-- > 0;) {
        const auto& step = m_steps[i];
        if (!read.at(step.result.index) && step.states.empty()) {
            continue;
        }
        stays[i] = 1;
        for (const Value value : read_by(step)) {
            read.at(value.index) = 1;
        }
        for (const Weight weight : step.weights) {
            weighs.at(weight.index) = 1;
        }
    }
    for (const auto& start : m_start_weights) {
        if (start) {
            weighs.at(start->index) = 1;
        }
    }
    for (size_t i = m_weights.size(); i-- > 0;) {
        if (const auto* part = std::get_if<Part>(&m_weights[i].from); part && weighs[i]) {
            weighs.at(part->of.index) = 1;
        }
    }

    std::vector<Weight> moved(m_weights.size());
    std::vector<WeightSource> weights;
    for (size_t i = 0; i < m_weights.size(); ++i) {
        if (!weighs[i]) {
            continue;
        }
        moved[i] = { static_cast<uint32_t>(weights.size()) };
        if (auto* part = std::get_if<Part>(&m_weights[i].from)) {
            part->of = moved[part->of.index];
        }
        weights.push_back(std::move(m_weights[i]));
    }
    m_weights = std::move(weights);
    for (auto& start : m_start_weights) {
        if (start) {
            start = moved[start->index];
        }
    }
    std::vector<Step> steps;
    for (size_t i = 0; i < m_steps.size(); ++i) {
        if (stays[i]) {
            std::ranges::for_each(m_steps[i].weights, [&](Weight& weight) { weight = moved[weight.index]; });
            steps.push_back(std::move(m_steps[i]));
        }
    }
    m_steps = std::move(steps);
}

std::expected<InferencePlan, std::string> InferenceGraph::plan(std::span<const TensorSpec> inputs, std::span<const uint32_t> numbers, std::span<const uint64_t> lengths) const
{
    const auto refuse = [](std::string why) { return std::unexpected(std::move(why)); };

    if (inputs.size() != m_inputs.size()) {
        return refuse(std::format("the graph has {} inputs and was given {}", m_inputs.size(), inputs.size()));
    }
    if (numbers.size() != m_numbers) {
        return refuse(std::format("the graph reads {} numbers and was given {}", m_numbers, numbers.size()));
    }
    if (m_outputs.empty() && m_kept.empty()) {
        return refuse("the graph has no output and keeps no value, so nothing could be read from a run");
    }
    for (const auto& list : { m_kept, m_outputs }) {
        for (const Value value : list) {
            if (value.index >= m_values) {
                return refuse(std::format("value {} is not one of this graph's {}", value.index, m_values));
            }
        }
    }
    for (size_t i = 0; i < m_weights.size(); ++i) {
        const auto& weight = m_weights[i];
        const auto count = TensorSpec::contiguous(TensorDType::of<float>(), weight.shape).element_count();
        if (!count || *count == 0) {
            return refuse(std::format("weight {} has the shape {}, which holds nothing", i, text(weight.shape)));
        }
        if (const auto* part = std::get_if<Part>(&weight.from)) {
            if (part->of.index >= i) {
                return refuse(std::format("weight {} is part of weight {}, which was not made before it", i, part->of.index));
            }
            const uint64_t whole = *TensorSpec::contiguous(TensorDType::of<float>(), m_weights[part->of.index].shape).element_count();
            if (part->first > whole || *count > whole - part->first) {
                return refuse(std::format("weight {} takes {} elements from {} on, of the {} in weight {}",
                    i, *count, part->first, whole, part->of.index));
            }
        }
    }

    InferencePlan plan;
    plan.values.resize(m_values);
    plan.places.resize(m_values);
    plan.steps.resize(m_steps.size());
    plan.states = m_states;
    plan.next_states.resize(m_states.size());
    std::vector<std::optional<size_t>> grows(m_states.size());
    if (!lengths.empty() && lengths.size() != m_states.size()) {
        return refuse(std::format("the graph keeps {} states and was given the lengths of {}", m_states.size(), lengths.size()));
    }
    for (uint32_t i = 0; i < m_states.size(); ++i) {
        grows[i] = std::ranges::contains(m_states[i], 0U) ? grows_along({ i }) : std::nullopt;
        if (grows[i] && !lengths.empty()) {
            plan.states[i][*grows[i]] = lengths[i];
        }
    }
    for (uint32_t value = 0; value < m_values; ++value) {
        plan.places[value].root = value;
    }

    for (size_t i = 0; i < inputs.size(); ++i) {
        const auto& declared = m_input_specs[i];
        auto spec = inputs[i];
        if (std::string why = diagnose_value(spec); !why.empty()) {
            return refuse(std::format("input {}: {}", i, why));
        }
        const bool fits = spec.rank() == declared.rank()
            && std::ranges::equal(spec.shape, declared.shape, [](uint64_t given, uint64_t wanted) { return wanted == 0 || given == wanted; });
        if (!fits) {
            return refuse(std::format("input {} is declared as {} and was given {}", i, text(declared.shape), text(spec.shape)));
        }
        if (spec.axes.empty() && !declared.axes.empty()) {
            if (declared.axes.size() != declared.rank()) {
                return refuse(std::format("input {} declares {} axes for {} extents", i, declared.axes.size(), declared.rank()));
            }
            spec = spec_of(spec.shape, roles_of(declared));
        }
        plan.places[m_inputs[i].index].home = InferencePlan::Home::Input;
        plan.values[m_inputs[i].index] = std::move(spec);
    }

    std::vector<size_t> work(m_steps.size(), 0);
    for (size_t i = 0; i < m_steps.size(); ++i) {
        const auto& step = m_steps[i];
        const auto refuse_step = [&](std::string_view why) {
            return std::unexpected(std::format("step {}, {}: {}", i, layer_name(step.layer), why));
        };
        Rules rules;
        for (const Value value : step.from) {
            if (value.index >= step.result.index && plan.places[value.index].home != InferencePlan::Home::Input) {
                return refuse_step(std::format("reads value {}, which was not made before it", value.index));
            }
            rules.values.push_back(plan.values[value.index]);
        }
        for (const Weight weight : step.weights) {
            if (weight.index >= m_weights.size()) {
                return refuse_step(std::format("reads weight {} of {}", weight.index, m_weights.size()));
            }
            rules.weights.push_back(m_weights[weight.index].shape);
        }
        for (const State state : step.states) {
            if (state.index >= m_states.size()) {
                return refuse_step(std::format("keeps state {} of {}", state.index, m_states.size()));
            }
            auto& kept = plan.states[state.index];
            const bool recurs = std::holds_alternative<Lstm>(step.layer) || std::holds_alternative<Gru>(step.layer) || std::holds_alternative<Rnn>(step.layer);
            if (recurs && !rules.values.empty() && rules.values.front().rank() == kept.size()) {
                for (size_t axis = 0; axis + 2 < kept.size(); ++axis) {
                    kept[axis] = kept[axis] == 0 ? rules.values.front().shape[axis] : kept[axis];
                }
            }
            if (std::holds_alternative<Recall>(step.layer) && !rules.values.empty() && !kept.empty() && kept.front() == 0) {
                kept.front() = rules.values.front().shape.front();
            }
            const auto along = grows[state.index];
            if (along && std::holds_alternative<Retain>(step.layer) && !rules.values.empty()) {
                Shape next = rules.values.front().shape;
                Shape now = kept;
                if (next.size() == now.size()) {
                    now[*along] = next[*along];
                }
                rules.states.push_back(now);
                plan.next_states[state.index] = std::move(now);
                continue;
            }
            if (std::ranges::contains(kept, 0U) && !along) {
                return refuse_step(std::format("reads state {} before a recurrent layer that gives it a size", state.index));
            }
            rules.states.push_back(kept);
        }
        for (const Number number : step.numbers) {
            if (number.index >= m_numbers) {
                return refuse_step(std::format("reads number {} of {}", number.index, m_numbers));
            }
            rules.numbers.push_back(numbers[number.index]);
        }
        if (!step.numbers.empty() && !std::holds_alternative<Slice>(step.layer) && !std::holds_alternative<Custom>(step.layer)) {
            return refuse_step("reads no numbers and was given some");
        }

        auto shaped = std::visit(rules, step.layer);
        if (!shaped) {
            return refuse_step(shaped.error());
        }
        const auto holds_nothing = [](const TensorSpec& spec) { return std::ranges::contains(spec.shape, 0U); };
        const bool from_nothing = std::ranges::any_of(rules.values, holds_nothing) || (std::holds_alternative<Recall>(step.layer) && grows[step.states.front().index]);
        if (const std::string why = diagnose_value(shaped->spec, from_nothing); !why.empty()) {
            return refuse_step(why);
        }
        if (std::ranges::any_of(rules.values, holds_nothing) && !holds_nothing(shaped->spec)) {
            const auto* reduce = std::get_if<Reduce>(&step.layer);
            const bool sums = reduce && reduce->op == Portal::Graphics::KernelOp::Sum && !reduce->mean;
            if (!sums && !std::holds_alternative<Concat>(step.layer)) {
                return refuse_step("is given a value with nothing in it, which only a join and a sum go on from");
            }
        }
        if (step.limit && (plan.values[step.limit->count.index].element_count() != 1 || step.limit->axis >= shaped->spec.rank())) {
            return refuse_step(std::format("is limited along axis {} of {} by a value of {}, and a count is one number",
                step.limit->axis, text(shaped->spec.shape), text(plan.values[step.limit->count.index].shape)));
        }
        plan.values[step.result.index] = std::move(shaped->spec);
        work[i] = shaped->work;

        auto& place = plan.places[step.result.index];
        if (std::holds_alternative<Reshape>(step.layer) || std::holds_alternative<Retain>(step.layer)) {
            place = plan.places[step.from.front().index];
        }
        if (std::holds_alternative<Constant>(step.layer)) {
            const auto* part = std::get_if<Part>(&m_weights[step.weights.front().index].from);
            if (!part || part->first % weight_alignment == 0) {
                place.home = InferencePlan::Home::Weight;
                place.weight = step.weights.front().index;
            }
        }
    }

    const auto in_place = states_in_place(m_steps, plan, states_behind(m_steps, plan));
    for (const auto& step : m_steps) {
        if (std::holds_alternative<Recall>(step.layer) && in_place[step.states.front().index]) {
            plan.places[step.result.index].home = InferencePlan::Home::State;
            plan.places[step.result.index].state = step.states.front().index;
        }
    }

    for (const auto& list : { m_kept, m_outputs }) {
        for (const Value value : list) {
            auto& root = plan.places[plan.places[value.index].root];
            if (root.home == InferencePlan::Home::State || root.home == InferencePlan::Home::Scratch || root.home == InferencePlan::Home::Weight) {
                root.home = InferencePlan::Home::Own;
            }
        }
    }

    for (size_t i = 0; i < m_states.size(); ++i) {
        if (plan.next_states[i].empty()) {
            plan.next_states[i] = plan.states[i];
        }
    }

    const auto after = needed_before(m_steps, plan);
    auto groups = counted_from_zero(m_steps.size());
    auto best = lay_out(m_steps, plan, work, groups);
    const auto most = static_cast<double>(best.scratch) * m_concurrency_memory;
    if (m_concurrency_memory >= 1.0F) {
        size_t fewest = m_steps.size();
        for (auto& candidate : { as_late_as_possible(m_steps, plan, after), as_soon_as_possible(m_steps, plan, after), in_step(m_steps, plan, after) }) {
            const size_t count = candidate.empty() ? 0 : std::ranges::max(candidate) + size_t { 1 };
            if (count >= fewest) {
                continue;
            }
            auto laid = lay_out(m_steps, plan, work, candidate);
            if (static_cast<double>(laid.scratch) <= most) {
                best = std::move(laid);
                fewest = count;
            }
        }
    }
    plan = std::move(best);

    for (auto& place : plan.places) {
        const auto& root = plan.places[place.root];
        place.home = root.home;
        place.offset = root.offset;
        place.weight = root.weight;
        place.state = root.state;
    }
    return plan;
}

bool InferenceGraph::holds_for(const InferencePlan& plan, std::span<const uint32_t> numbers) const
{
    return numbers.size() == m_numbers && std::ranges::all_of(m_steps, [&](const Step& step) {
        const auto* layer = std::get_if<Slice>(&step.layer);
        if (!layer || step.numbers.empty()) {
            return true;
        }
        Rules rules;
        std::ranges::transform(step.from, std::back_inserter(rules.values), [&](Value value) { return plan.values[value.index]; });
        std::ranges::transform(step.numbers, std::back_inserter(rules.numbers), [&](Number number) { return numbers[number.index]; });
        const auto shaped = rules(*layer);
        return shaped && shaped->spec.shape == plan.values[step.result.index].shape;
    });
}

} // namespace MayaFlux::Yantra
