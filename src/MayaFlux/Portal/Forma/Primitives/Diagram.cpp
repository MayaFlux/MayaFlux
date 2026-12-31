#include "Diagram.hpp"

#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Dressing.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"

namespace MayaFlux::Portal::Forma {

size_t Diagram::box(Box added)
{
    const auto known = std::ranges::find_if(boxes, [&added](const Box& one) { return one.of == added.of && one.at == added.at; });
    const auto index = static_cast<size_t>(known - boxes.begin());
    if (known == boxes.end())
        boxes.push_back(std::move(added));
    return index;
}

void Diagram::join(size_t from, size_t to, std::string name)
{
    Wire made { .from = from, .to = to, .name = std::move(name) };
    if (!std::ranges::contains(wires, made))
        wires.push_back(std::move(made));
}

bool Diagram::same_shape(const Diagram& other) const
{
    return down == other.down && wires == other.wires && std::ranges::equal(boxes, other.boxes, [](const Box& one, const Box& two) {
        return one.of == two.of && one.at == two.at && one.name == two.name;
    });
}

namespace {

    constexpr float k_plot_rows = 3.F; ///< Of a box that draws values
    constexpr float k_name_rows = 1.2F; ///< Of one that does not
    constexpr float k_apart_rows = 0.6F;
    constexpr float k_wire_rows = 1.2F; ///< From one named wire to the next where they arrive
    constexpr float k_gap_share = 0.28F;
    constexpr float k_down_apart_rows = 1.4F; ///< Between two levels from the top down, for a name on the wire
    constexpr float k_down_share = 0.72F; ///< Of its room a box takes from the top down, for wires to go round it
    constexpr size_t k_wire_steps = 12;
    constexpr uint32_t k_draw_every = 2;
    constexpr uint32_t k_look_every = 30;

    using Shapes = std::vector<float>;

    void add_box(Shapes& out, const Kinesis::AABB2D& box, const glm::vec4& color)
    {
        out.insert(out.end(), { box.min.x, box.max.x, box.min.y, box.max.y, color.r, color.g, color.b });
    }

    void add_line(Shapes& out, glm::vec2 from, glm::vec2 to, const glm::vec4& color)
    {
        out.insert(out.end(), { from.x, from.y, to.x, to.y, color.r, color.g, color.b });
    }

    void add_outline(Shapes& out, const Kinesis::AABB2D& box, const glm::vec4& color)
    {
        const std::array corners { box.min, glm::vec2 { box.max.x, box.min.y }, box.max, glm::vec2 { box.min.x, box.max.y } };
        for (size_t i = 0; i < corners.size(); ++i)
            add_line(out, corners[i], corners[(i + 1) % corners.size()], color);
    }

    /** One diagram on screen: the boxes, the lines over them and the text over those. */
    struct Drawn {
        struct Spot {
            size_t column {};
            Kinesis::AABB2D box {};
        };

        struct Path {
            glm::vec2 from {};
            glm::vec2 to {};
            float sag {}; ///< How far a wire that goes back passes beside the boxes it joins
        };

        std::weak_ptr<Presented> view;
        const Accessor* accessor {};
        Mapped<Shapes> boxes;
        Mapped<Shapes> lines;
        std::weak_ptr<Arranged> node;
        Diagram diagram;
        std::vector<Spot> spots; ///< Of each box
        std::vector<Path> paths; ///< Of each wire
        std::vector<Pastelle::Label> labels;
        std::vector<uint32_t> owned;
        uint32_t frames {};

        /** Height of a box: for its values or its name, and for a line of text over each named wire that arrives. */
        [[nodiscard]] float rows_of(size_t box) const
        {
            const auto named = std::ranges::count_if(diagram.wires, [box](const auto& wire) { return wire.to == box && !wire.name.empty(); });
            const float arriving = named > 1 ? static_cast<float>(std::ranges::count(diagram.wires, box, &Diagram::Wire::to)) + 1.F : 0.F;
            return std::max<float>(diagram.boxes[box].values ? k_plot_rows : k_name_rows, k_wire_rows * arriving);
        }

        /** Put a box one column left of the leftmost it gives to. A wire back to one still being placed does not count. */
        size_t settle(size_t box, std::vector<uint8_t>& state)
        {
            state[box] = 1;
            for (const auto& wire : diagram.wires) {
                if (wire.from != box || state[wire.to] == 1)
                    continue;
                const size_t next = state[wire.to] == 2 ? spots[wire.to].column : settle(wire.to, state);
                spots[box].column = std::max<size_t>(spots[box].column, next + 1);
            }
            state[box] = 2;
            return spots[box].column;
        }

        /** Read the diagram again. @return Whether its shape is not what it was. */
        bool look()
        {
            auto next = accessor->as<Diagram>()->read().value_or(Diagram {});
            if (next.same_shape(diagram))
                return false;
            diagram = std::move(next);
            spots.assign(diagram.boxes.size(), {});
            std::vector<uint8_t> state(spots.size());
            for (size_t i = 0; i < spots.size(); ++i) {
                if (state[i] == 0)
                    settle(i, state);
            }
            return true;
        }

        [[nodiscard]] float rows() const
        {
            std::map<size_t, float> tall;
            if (diagram.down) {
                for (size_t i = 0; i < spots.size(); ++i)
                    tall[spots[i].column] = std::max<float>(tall[spots[i].column], rows_of(i) + k_down_apart_rows);
                return std::max<float>(std::ranges::fold_left(tall | std::views::values, 0.F, std::plus {}), 1.F);
            }
            for (size_t i = 0; i < spots.size(); ++i)
                tall[spots[i].column] += rows_of(i) + k_apart_rows;
            return tall.empty() ? 1.F : std::ranges::max(tall | std::views::values);
        }

        void lay(const Kinesis::AABB2D& area)
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;

            auto& surface = shown->surface();
            const auto metrics = Pastelle::Metrics::of(surface);
            const auto& look = shown->options().look;
            const float row_tall = area.height() / rows();

            size_t columns = 1;
            for (const auto& spot : spots)
                columns = std::max(columns, spot.column + 1);
            float named = 0.F;
            for (const auto& one : diagram.wires)
                named = std::max<float>(named, metrics.width_of(one.name));
            const float share = area.width() / static_cast<float>(columns);
            const float gap = std::min<float>(std::max<float>(share * k_gap_share, named), share * 0.5F);

            const bool down = diagram.down;
            auto levels = Arranged::group(down ? column() : row(gap));
            for (size_t i = columns; i-- > 0;) {
                const auto lanes = levels->add(Arranged::group(down ? row() : column()));
                float tallest = 0.F;
                for (size_t at = 0; at < spots.size(); ++at) {
                    if (spots[at].column != i)
                        continue;
                    const float tall_rows = rows_of(at);
                    tallest = std::max<float>(tallest, tall_rows + k_down_apart_rows);
                    lanes->add(Arranged::leaf({ .share = { 1.F, down ? 1.F : tall_rows + k_apart_rows } }, [&spot = spots[at], down, tall = tall_rows * row_tall](const Kinesis::AABB2D& lane) {
                        const float low = lane.center().y - 0.5F * tall;
                        const float half = 0.5F * lane.width() * (down ? k_down_share : 1.F);
                        spot.box = { .min = { lane.center().x - half, low }, .max = { lane.center().x + half, low + tall } };
                    }));
                }
                lanes->claim.share = { 1.F, down ? tallest : 1.F };
            }
            levels->arrange({ .min = area.min + metrics.pad, .max = area.max - metrics.pad }, surface.extent());

            Shapes drawn;
            add_box(drawn, area, look.well);
            for (size_t i = 0; i < spots.size(); ++i) {
                add_box(drawn, spots[i].box, look.control);
                if (diagram.boxes[i].values)
                    add_box(drawn, well_of(spots[i], metrics.pixel, row_tall), look.well);
            }
            boxes.state->write(std::move(drawn));
            boxes.sync(&surface.layer());
            surface.layer().set_bounds(boxes.element.id, area);

            paths.clear();
            std::vector<float> arrived(spots.size());
            for (const auto& one : diagram.wires) {
                const auto& from = spots[one.from];
                const auto& to = spots[one.to];
                const auto arriving = static_cast<float>(std::ranges::count(diagram.wires, one.to, &Diagram::Wire::to));
                const float along = ++arrived[one.to] / (arriving + 1.F);
                const bool back = from.column <= to.column;
                if (down) {
                    paths.push_back({
                        .from = { from.box.center().x, from.box.min.y },
                        .to = { to.box.min.x + along * to.box.width(), to.box.max.y },
                        .sag = back ? 0.55F * from.box.width() : 0.F,
                    });
                    continue;
                }
                paths.push_back({
                    .from = { from.box.max.x, from.box.center().y },
                    .to = { to.box.min.x, to.box.max.y - along * to.box.height() },
                    .sag = back ? 0.5F * from.box.height() + 0.4F * k_apart_rows * row_tall : 0.F,
                });
            }

            const bool fresh = labels.empty();
            size_t said = 0;
            const auto say = [&](const Kinesis::AABB2D& box, const std::string& text, const glm::vec4& color) {
                if (fresh) {
                    labels.push_back(Pastelle::label(surface, metrics, owned, box, text, color));
                    surface.layer().relate(boxes.element.id, labels.back().id);
                } else {
                    Pastelle::relabel(surface, metrics, labels[said++], box, text, color);
                }
            };
            for (size_t i = 0; i < spots.size(); ++i) {
                const auto& box = spots[i].box;
                const float low = diagram.boxes[i].values ? box.max.y - row_tall : box.min.y;
                say({ .min = { box.min.x, low }, .max = box.max }, diagram.boxes[i].name, look.text);
            }
            for (size_t i = 0; i < paths.size(); ++i) {
                if (diagram.wires[i].name.empty())
                    continue;
                const glm::vec2 end = paths[i].to;
                const float left = down ? end.x : end.x - gap;
                const float right = down ? std::min<float>(end.x + metrics.width_of(diagram.wires[i].name), area.max.x) : end.x;
                say({ .min = { left, end.y }, .max = { right, end.y + metrics.row } }, diagram.wires[i].name, look.faded);
            }
            draw(*shown);
        }

        /** Where a box draws its trace: under its name. */
        static Kinesis::AABB2D well_of(const Spot& spot, glm::vec2 pixel, float row_tall)
        {
            return { .min = spot.box.min + 2.F * pixel, .max = { spot.box.max.x - 2.F * pixel.x, spot.box.max.y - row_tall } };
        }

        /** The wires, an outline round each marked box, and in each box the lowest to the highest value of every pixel across. */
        void draw(Presented& shown)
        {
            const auto& look = shown.options().look;
            const glm::vec2 pixel = 2.F / glm::max(glm::vec2(shown.surface().extent()), glm::vec2(1.F));
            Shapes drawn;
            for (const auto& [from, to, sag] : paths) {
                const auto at = [&](size_t step) {
                    const float t = static_cast<float>(step) / static_cast<float>(k_wire_steps);
                    const float eased = glm::smoothstep(0.F, 1.F, t);
                    const float round = sag * glm::sin(glm::pi<float>() * t);
                    if (diagram.down)
                        return glm::vec2 { glm::mix(from.x, to.x, eased) + round, glm::mix(from.y, to.y, t) };
                    return glm::vec2 { glm::mix(from.x, to.x, t), glm::mix(from.y, to.y, eased) - round };
                };
                for (size_t step = 0; step < k_wire_steps; ++step)
                    add_line(drawn, at(step), at(step + 1), look.branch);
            }
            for (size_t box = 0; box < spots.size(); ++box) {
                if (diagram.boxes[box].marked && diagram.boxes[box].marked())
                    add_outline(drawn, spots[box].box, look.chosen);
                const auto values = diagram.boxes[box].values ? diagram.boxes[box].values() : std::vector<double> {};
                if (values.empty())
                    continue;
                const auto well = well_of(spots[box], pixel, spots[box].box.height() / rows_of(box));
                const auto [low, high] = std::ranges::minmax(values);
                const auto lift = [&, low = low, span = high - low](double value) {
                    const double along = span > 0.0 ? (value - low) / span : 0.5;
                    return well.min.y + static_cast<float>(along) * (well.height() - pixel.y);
                };
                const auto window = static_cast<uint32_t>(std::max<size_t>(values.size() / std::max<size_t>(static_cast<size_t>(well.width() / pixel.x), 1), 1));
                const size_t across = values.size() / window;
                const auto least = Kinesis::Discrete::min(values, across, window, window);
                const auto most = Kinesis::Discrete::max(values, across, window, window);
                for (size_t i = 0; i < across; ++i) {
                    const float x = well.min.x + well.width() * (static_cast<float>(i) + 0.5F) / static_cast<float>(across);
                    add_line(drawn, { x, lift(least[i]) }, { x, lift(most[i]) + pixel.y }, look.chosen);
                }
            }
            lines.state->write(std::move(drawn));
            lines.sync(&shown.surface().layer());
        }

        void follow()
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;
            ++frames;
            if (frames % k_look_every == 0 && look()) {
                shown->surface().destroy(owned);
                labels.clear();
                if (const auto held = node.lock())
                    held->claim.pixels.y = rows() * shown->row_pixels();
                shown->arrange(shown->options().area);
            } else if (const auto* element = shown->surface().layer().get(boxes.element.id); frames % k_draw_every == 0 && element && element->visible) {
                draw(*shown);
            }
        }
    };

}

Grip diagram_grip()
{
    return {
        .rows = k_plot_rows + k_apart_rows,
        .place = [](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            if (!accessor.as<Diagram>())
                return nullptr;

            const auto drawn = std::make_shared<Drawn>();
            drawn->view = view.weak_from_this();
            drawn->accessor = &accessor;
            static_cast<void>(drawn->look());

            auto& surface = view.surface();
            const auto shape = [&surface](GeometryFn<Shapes> geometry, Graphics::PrimitiveTopology topology) {
                auto made = internal::atelier().create_element<Shapes>(surface, std::move(geometry), Shapes {}, topology);
                surface.layer().set_interactive(made.element.id, false);
                return made;
            };
            drawn->boxes = shape(Geometry::tinted_boxes(Pastelle::Metrics::of(surface).pixel, 3.F), Graphics::PrimitiveTopology::TRIANGLE_LIST);
            drawn->lines = shape(Geometry::tinted_lines(1.5F), Graphics::PrimitiveTopology::LINE_LIST);
            const uint32_t id = drawn->boxes.element.id;
            surface.layer().relate(id, drawn->lines.element.id);
            view.adopt(id);
            view.watch(id, [drawn] { drawn->follow(); });

            auto node = Arranged::element(surface.layer_ptr(), id,
                { .pixels = { 0.F, drawn->rows() * view.row_pixels() }, .share = { 1.F, 0.F } },
                [weak = std::weak_ptr<Drawn>(drawn)](const Kinesis::AABB2D& box) {
                    if (const auto held = weak.lock())
                        held->lay(box);
                });
            drawn->node = node;
            return node;
        },
    };
}

} // namespace MayaFlux::Portal::Forma
