#include "OperationsView.hpp"

#include "TreeWindow.hpp"

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Shapes.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Grips.hpp"

#include "MayaFlux/Kakshya/NDData/CompositeAccess.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Utils/RegionUtils.hpp"
#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Yantra/Sorters/RegionKeySorter.hpp"
#include "MayaFlux/Yantra/Transformers/TensorConverter.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;
namespace Pastelle = Portal::Forma::Pastelle;

namespace {

    using Topology = Portal::Graphics::PrimitiveTopology;
    using Data = OperationsView::Data;
    using Container = std::shared_ptr<Kakshya::SignalSourceContainer>;
    using Rows = std::vector<std::vector<double>>;
    using Tensor = std::shared_ptr<Kakshya::TensorContainer>;
    using Assembly = std::shared_ptr<Kakshya::MeshAssemblyContainer>;
    using Segments = std::vector<Kakshya::RegionSegment>;

    constexpr float k_gutter = 14.0F;
    constexpr float k_radius = 5.0F;
    constexpr float k_dot = 5.0F;
    constexpr float k_line_thickness = 2.0F;
    constexpr float k_stacked_below = 900.0F;
    constexpr size_t k_points = 600;
    constexpr size_t k_lines = 8;

    const glm::vec4 k_clear { 0.0F, 0.0F, 0.0F, 0.0F };

    constexpr std::array<std::pair<OperationType, std::string_view>, 5> k_categories { {
        { OperationType::ANALYZER, "Analyzer" },
        { OperationType::EXTRACTOR, "Extractor" },
        { OperationType::SORTER, "Sorter" },
        { OperationType::TRANSFORMER, "Transformer" },
        { OperationType::CUSTOM, "Custom" },
    } };

    /** The class held by a Datum, as it is written. */
    std::string data_name(std::type_index datum)
    {
        const std::array<std::pair<std::type_index, std::string_view>, 13> known { {
            { typeid(Datum<Data>), "DataVariant" },
            { typeid(Datum<Container>), "container" },
            { typeid(Datum<Eigen::MatrixXd>), "MatrixXd" },
            { typeid(Datum<Eigen::VectorXd>), "VectorXd" },
            { typeid(Datum<Rows>), "rows" },
            { typeid(Datum<Kakshya::RegionGroup>), "RegionGroup" },
            { typeid(Datum<Kakshya::Region>), "Region" },
            { typeid(Datum<Segments>), "segments" },
            { typeid(Datum<Kakshya::CompositeArray>), "CompositeArray" },
            { typeid(Datum<Kakshya::DataVariant>), "one DataVariant" },
            { typeid(Datum<Tensor>), "TensorContainer" },
            { typeid(Datum<std::shared_ptr<Kakshya::CompositeContainer>>), "CompositeContainer" },
            { typeid(Datum<std::shared_ptr<Kakshya::MeshAssemblyContainer>>), "mesh assembly" },
        } };
        const auto found = std::ranges::find(known, datum, &std::pair<std::type_index, std::string_view>::first);
        return found == known.end() ? "other" : std::string(found->second);
    }

    template <typename In, typename Out>
    bool join(ComputeMatrix& matrix, const std::string& name, const std::any& operation)
    {
        const auto* held = std::any_cast<std::shared_ptr<ComputeOperation<In, Out>>>(&operation);
        return held && matrix.add_operation(name, *held);
    }

    using Sound = std::shared_ptr<Kakshya::SoundStreamContainer>;

    /** What travels with a datum, whatever it holds. */
    struct Carried {
        std::unordered_map<std::string, std::any> metadata;
        Facets facets;
        std::shared_ptr<Kakshya::SignalSourceContainer> container;
    };

    /** Call @p visit with the Datum an any holds, when it is one a chain passes on. */
    template <typename Visit>
    bool with_datum(std::any& datum, Visit visit)
    {
        const auto as = [&]<typename T>() {
            if (auto* held = std::any_cast<Datum<T>>(&datum)) {
                visit(*held);
                return true;
            }
            return false;
        };
        return as.template operator()<Data>() || as.template operator()<Container>() || as.template operator()<Eigen::MatrixXd>()
            || as.template operator()<Eigen::VectorXd>() || as.template operator()<Rows>() || as.template operator()<Kakshya::RegionGroup>()
            || as.template operator()<Kakshya::Region>() || as.template operator()<Segments>()
            || as.template operator()<Kakshya::CompositeArray>();
    }

    Carried carried(std::any datum)
    {
        Carried out;
        with_datum(datum, [&out](auto& held) {
            out = { .metadata = held.metadata, .facets = held.facets, .container = held.get_container() };
        });
        return out;
    }

    /** Whether a datum holds what a later step works on, as against measurements of it. */
    bool is_material(const std::any& datum)
    {
        const std::type_index holds = datum.type();
        return holds == typeid(Datum<Container>) || holds == typeid(Datum<Data>) || holds == typeid(Datum<Rows>)
            || holds == typeid(Datum<Kakshya::RegionGroup>) || holds == typeid(Datum<Kakshya::Region>)
            || holds == typeid(Datum<Segments>);
    }

    /**
     * The samples regions cover in a container, joined in order, a vector for each channel.
     *
     * A container stored interleaved, as a file loaded by the IOManager is, answers a region with one variant of
     * its channels' samples alternating, which is taken apart here by the channels the region covers.
     */
    Data region_samples(const std::vector<Kakshya::Region>& regions, const Container& container)
    {
        const auto channels = static_cast<uint32_t>(container->get_structure().get_channel_count());
        std::vector<std::vector<double>> joined(channels);

        if (container->get_structure().organization != Kakshya::OrganizationStrategy::INTERLEAVED) {
            Kakshya::iterate_region_channels(regions, container, channels, {},
                [&joined](size_t, uint32_t channel, std::span<double> samples) {
                    joined[channel].insert(joined[channel].end(), samples.begin(), samples.end());
                });
            return Data(joined.begin(), joined.end());
        }

        for (const auto& region : regions) {
            const auto variants = container->get_region_data(region);
            if (variants.empty()) {
                continue;
            }
            std::vector<double> storage;
            Kakshya::extract_from_variant<double>(variants.front(), storage);
            const bool ranged = region.start_coordinates.size() > 1 && region.end_coordinates.size() > 1;
            const size_t first = ranged ? std::min<size_t>(region.start_coordinates[1], channels - 1) : 0;
            const size_t covered = ranged
                ? std::clamp<size_t>(region.end_coordinates[1] - region.start_coordinates[1] + 1, 1, channels - first)
                : channels;
            for (size_t i = 0; i < storage.size(); ++i) {
                joined[first + i % covered].push_back(storage[i]);
            }
        }
        return Data(joined.begin(), joined.end());
    }

    /**
     * A datum as a form takes it. What is already data is passed on as it is. A
     * container is read for a class with no container form, and so are the
     * regions of one. Empty when the datum is not taken that way.
     */
    std::any as_input(std::type_index wanted, const std::any& datum)
    {
        if (wanted == datum.type()) {
            return datum;
        }
        const Carried held = carried(datum);
        const auto with = [&held](auto made) {
            made.metadata = held.metadata;
            made.facets = held.facets;
            return std::any(std::move(made));
        };
        if (const auto* rows = std::any_cast<Datum<Rows>>(&datum)) {
            return wanted == typeid(Datum<Data>) ? with(Datum<Data> { Data(rows->data.begin(), rows->data.end()) }) : std::any {};
        }
        if (!held.container) {
            return {};
        }
        if (const auto* group = std::any_cast<Datum<Kakshya::RegionGroup>>(&datum)) {
            return wanted == typeid(Datum<Data>) && !group->data.regions.empty()
                ? with(Datum<Data> { region_samples(group->data.regions, held.container) })
                : std::any {};
        }
        if (const auto* region = std::any_cast<Datum<Kakshya::Region>>(&datum)) {
            return wanted == typeid(Datum<Data>) ? with(Datum<Data> { region_samples({ region->data }, held.container) }) : std::any {};
        }
        if (const auto* segments = std::any_cast<Datum<Segments>>(&datum)) {
            if (segments->data.empty()) {
                return {};
            }
            std::vector<Kakshya::Region> covered;
            covered.reserve(segments->data.size());
            for (const auto& segment : segments->data) {
                covered.push_back(segment.covered());
            }
            if (wanted == typeid(Datum<Data>)) {
                return with(Datum<Data> { region_samples(covered, held.container) });
            }
            if (wanted == typeid(Datum<Kakshya::RegionGroup>)) {
                Kakshya::RegionGroup group("segments");
                group.regions = std::move(covered);
                return with(Datum<Kakshya::RegionGroup> { std::move(group), held.container });
            }
            return {};
        }
        if (datum.type() != typeid(Datum<Container>)) {
            return {};
        }

        const auto sound = std::dynamic_pointer_cast<Kakshya::SoundStreamContainer>(held.container);
        if (!sound || sound->get_num_frames() == 0 || sound->get_num_channels() == 0) {
            return {};
        }
        const auto whole = Kakshya::Region::audio_span(0, sound->get_num_frames() - 1, 0, sound->get_num_channels() - 1);
        if (wanted == typeid(Datum<Data>)) {
            Data channels;
            for (uint32_t channel = 0; channel < sound->get_num_channels(); ++channel) {
                channels.emplace_back(Kakshya::extract_region_channel(whole, held.container, channel));
            }
            return with(Datum<Data> { std::move(channels), held.container });
        }
        if (wanted == typeid(Datum<Kakshya::Region>)) {
            return with(Datum<Kakshya::Region> { whole, held.container });
        }
        if (wanted == typeid(Datum<Kakshya::RegionGroup>)) {
            Kakshya::RegionGroup group("whole");
            group.add_region(whole);
            return with(Datum<Kakshya::RegionGroup> { std::move(group), held.container });
        }
        if (wanted == typeid(Datum<Segments>)) {
            return with(Datum<Segments> { Segments { Kakshya::RegionSegment(whole) }, held.container });
        }
        return {};
    }

    /** The frames of the regions a datum holds, as region_samples joins them; nothing for any other datum. */
    std::vector<std::pair<size_t, size_t>> joined_spans(const std::any& datum)
    {
        std::vector<std::pair<size_t, size_t>> spans;
        const auto add = [&spans](const Kakshya::Region& region) {
            if (!region.start_coordinates.empty() && !region.end_coordinates.empty()) {
                spans.emplace_back(region.start_coordinates[0], region.end_coordinates[0] + 1);
            }
        };
        if (const auto* group = std::any_cast<Datum<Kakshya::RegionGroup>>(&datum)) {
            std::ranges::for_each(group->data.regions, add);
        } else if (const auto* region = std::any_cast<Datum<Kakshya::Region>>(&datum)) {
            add(region->data);
        } else if (const auto* segments = std::any_cast<Datum<Segments>>(&datum)) {
            for (const auto& segment : segments->data) {
                add(segment.covered());
            }
        }
        return spans;
    }

    /** An answer that came without a container keeps the one that was given. */
    void carry(std::any& answer, const std::any& given)
    {
        if (const auto before = carried(given).container) {
            with_datum(answer, [&before](auto& held) {
                if (!held.get_container()) {
                    held.set_container(before);
                }
            });
        }
    }

    /** Give every value of one tree to the one of the same name in another. */
    void copy_values(const AccessorTree& from, const AccessorTree& to)
    {
        for (const auto& value : from.values) {
            const auto found = std::ranges::find(to.values, value.name, &Accessor::name);
            if (value.parsable() && found != to.values.end()) {
                static_cast<void>(found->parse(value.text()));
            }
        }
        for (const auto& tree : from.trees) {
            const auto found = std::ranges::find(to.trees, tree.name, &AccessorTree::name);
            if (found != to.trees.end()) {
                copy_values(tree, *found);
            }
        }
    }

    /** The data a class takes in any of its forms, containers first. */
    std::string taken_by(const std::vector<OperationRegistry::Entry>& forms)
    {
        std::string out;
        for (const auto& form : forms) {
            for (const auto input : form.inputs) {
                out += (out.empty() ? "" : " or ") + data_name(input);
            }
        }
        return out;
    }

} // namespace

/** One step's tree in a window, presented once the window has a size. */

const Facet<std::vector<std::pair<size_t, size_t>>>& joined_from()
{
    static const Facet<std::vector<std::pair<size_t, size_t>>> key;
    return key;
}

OperationsView::OperationsView(Forma::Surface surface, std::shared_ptr<const OperationRegistry> registry,
    std::vector<ConfigAction> actions, Explain explain)
    : m_surface(std::move(surface))
    , m_registry(registry ? std::move(registry) : std::make_shared<const OperationRegistry>(make_default_registry()))
    , m_actions(std::move(actions))
    , m_explain(std::move(explain))
    , m_running([](std::exception_ptr failed) {
        try {
            std::rethrow_exception(std::move(failed));
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::AsyncIO, "OperationsView: what a run answered was not taken: {}", e.what());
        } catch (...) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::AsyncIO, "OperationsView: what a run answered was not taken");
        }
    })
{
    gather();
}

OperationsView::~OperationsView()
{
    if (m_in_flight || !m_waiting.empty()) {
        MF_WARN(Journal::Component::Yantra, Journal::Context::AsyncIO,
            "OperationsView: closed with {} run{} unanswered, whose answers are dropped",
            m_waiting.size() + (m_in_flight ? 1 : 0), m_waiting.size() + (m_in_flight ? 1 : 0) == 1 ? "" : "s");
    }
}

void OperationsView::gather()
{
    OperationRegistry unlisted;
    unlisted.add<RegionKeySorter>().add<TensorConverter>();
    OperationRegistry models;
    add_model_operations(models);

    /* One offer for a class and what it gives. A class that gives what it takes is one offer. */
    const auto gives = [](const OperationRegistry::Entry& entry) {
        return entry.input == entry.output ? std::type_index(typeid(void)) : entry.output;
    };
    const auto offer = [this, &gives](const OperationRegistry::Entry& entry) {
        const auto same = std::ranges::find_if(m_offers, [&](const auto& forms) {
            return forms.front().name == entry.name && gives(forms.front()) == gives(entry);
        });
        if (same == m_offers.end()) {
            m_offers.push_back({ entry });
        } else if (std::ranges::find(*same, entry.type, &OperationRegistry::Entry::type) == same->end()) {
            same->push_back(entry);
        }
    };

    m_offers.clear();
    std::ranges::for_each(m_registry->entries(), offer);
    std::ranges::for_each(unlisted.entries(), offer);
    std::ranges::for_each(models.entries(), offer);

    const auto preference = [](const OperationRegistry::Entry& entry) {
        if (entry.input == typeid(Datum<Container>)) {
            return 0;
        }
        return entry.input == typeid(Datum<Data>) ? 1 : 2;
    };
    for (auto& forms : m_offers) {
        std::ranges::stable_sort(forms, {}, preference);
    }
}

std::vector<std::string> OperationsView::offered() const
{
    std::vector<std::string> out;
    out.reserve(m_offers.size());
    for (const auto& forms : m_offers) {
        out.push_back(forms.front().name);
    }
    return out;
}

bool OperationsView::needs_assets(size_t offer) const
{
    return offer < m_offers.size() && !m_offers[offer].front().assets.empty();
}

bool OperationsView::add(size_t offer)
{
    if (offer >= m_offers.size()) {
        return false;
    }
    const auto& forms = m_offers[offer];
    const auto& first = forms.front();
    m_warned.reset();
    m_dirty = true;

    Picked picked { .name = first.name, .running = { .entry = first }, .assets = needs_assets(offer) };
    for (const auto& entry : forms) {
        picked.forms.push_back({ .entry = entry });
    }
    const auto taken = [this](const std::string& wanted) {
        return std::ranges::find(m_picked, wanted, &Picked::name) != m_picked.end();
    };
    for (int next = 2; taken(picked.name); ++next) {
        picked.name = std::format("{} {}", first.name, next);
    }
    try {
        picked.forms.front().made = first.make();
        picked.forms.front().made->second.name = picked.name;
    } catch (const std::exception& e) {
        m_said = std::format("{} could not be made: {}", first.name, e.what());
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "OperationsView: {}", m_said);
        return false;
    }
    m_picked.push_back(std::move(picked));
    m_chosen = m_picked.size() - 1;
    m_adding = false;
    changed();
    return true;
}

bool OperationsView::add(std::string_view name)
{
    for (size_t i = 0; i < m_offers.size(); ++i) {
        if (m_offers[i].front().name == name) {
            return add(i);
        }
    }
    return false;
}

void OperationsView::pick_offer(size_t offer)
{
    if (const auto missing = m_offers[offer].front().missing_assets(); !missing.empty()) {
        m_warned = offer;
        m_said = std::format("{} has no weights at {}.", m_offers[offer].front().name, missing.front());
        return;
    }
    m_warned.reset();
    static_cast<void>(add(offer));
}

void OperationsView::remove(size_t picked)
{
    if (picked >= m_picked.size()) {
        return;
    }
    m_picked.erase(m_picked.begin() + static_cast<std::ptrdiff_t>(picked));
    if (m_chosen > picked || m_chosen >= m_picked.size()) {
        m_chosen = m_chosen == 0 ? 0 : m_chosen - 1;
    }
    changed();
}

void OperationsView::move(size_t picked, int by)
{
    if (picked >= m_picked.size()) {
        return;
    }
    const auto to = static_cast<size_t>(std::clamp<int64_t>(
        static_cast<int64_t>(picked) + by, 0, static_cast<int64_t>(m_picked.size()) - 1));
    if (to == picked) {
        return;
    }
    auto moved = std::move(m_picked[picked]);
    m_picked.erase(m_picked.begin() + static_cast<std::ptrdiff_t>(picked));
    m_picked.insert(m_picked.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
    m_chosen = to;
    changed();
}

void OperationsView::choose(size_t picked)
{
    if (picked < m_picked.size()) {
        m_chosen = picked;
        m_dirty = true;
    }
}

void OperationsView::take_picks(OperationsView& from)
{
    from.drop_config();
    m_picked = std::exchange(from.m_picked, {});
    m_results = std::exchange(from.m_results, {});
    m_trees = std::exchange(from.m_trees, {});
    m_chosen = std::exchange(from.m_chosen, 0);
    m_as = from.m_as;
    from.m_dirty = true;
    m_dirty = true;
}

std::vector<std::string> OperationsView::picked() const
{
    std::vector<std::string> out;
    out.reserve(m_picked.size());
    for (const auto& one : m_picked) {
        out.push_back(one.name);
    }
    return out;
}

AccessorTree OperationsView::controls(size_t picked) const
{
    AccessorTree out = picked < m_picked.size() ? m_picked[picked].forms.front().made->second : AccessorTree {};
    if (m_explain) {
        m_explain(out);
    }
    return out;
}

void OperationsView::run_as(OperationsAs as)
{
    m_as = as;
    changed();
}

void OperationsView::changed()
{
    m_results.clear();
    m_trees.clear();
    m_said.clear();
    m_dirty = true;
}

bool OperationsView::takes_one_channel() const
{
    return std::ranges::any_of(m_picked, &Picked::assets);
}

void OperationsView::keep_numbers(const std::string& name, const std::any& answer)
{
    std::vector<std::vector<double>> lines;
    size_t total = 0;
    if (const auto* matrix = std::any_cast<Datum<Eigen::MatrixXd>>(&answer)) {
        total = static_cast<size_t>(matrix->data.cols());
        for (Eigen::Index column = 0; column < matrix->data.cols() && lines.size() < k_lines; ++column) {
            auto& line = lines.emplace_back();
            for (Eigen::Index row = 0; row < matrix->data.rows(); ++row) {
                line.push_back(matrix->data(row, column));
            }
        }
    } else if (const auto* rows = std::any_cast<Datum<Rows>>(&answer)) {
        total = rows->data.size();
        lines.assign(rows->data.begin(), rows->data.begin() + static_cast<std::ptrdiff_t>(std::min(total, k_lines)));
    }
    if (lines.empty() || lines.front().empty()) {
        return;
    }

    Series series { .name = name };
    double low = std::numeric_limits<double>::max();
    double high = std::numeric_limits<double>::lowest();
    const size_t length = lines.front().size();
    for (const auto& line : lines) {
        const size_t points = std::min(line.size(), k_points);
        auto& kept = series.lines.emplace_back();
        for (size_t i = 0; i < points; ++i) {
            const size_t from = i * line.size() / points;
            const size_t to = std::max((i + 1) * line.size() / points, from + 1);
            double held = line[from];
            for (size_t at = from; at < to; ++at) {
                if (std::isfinite(line[at]) && !(std::abs(line[at]) <= std::abs(held))) {
                    held = line[at];
                }
            }
            held = std::isfinite(held) ? held : 0.0;
            low = std::min(low, held);
            high = std::max(high, held);
            kept.push_back(static_cast<float>(held));
        }
    }
    series.low = static_cast<float>(low);
    series.high = static_cast<float>(high);
    series.says = std::format("{}: {} values, {:.4g} to {:.4g}", name, length, low, high);
    if (total > lines.size()) {
        series.says += std::format(", first {} of {}", lines.size(), total);
    }
    m_results.push_back(std::move(series));
}

ComputationPipeline<OperationsView::Data> OperationsView::pipeline() const
{
    ComputationPipeline<Data> out;
    for (const auto& one : m_picked) {
        const auto& binding = one.forms.front().made->first;
        if (const auto* held = std::any_cast<std::shared_ptr<ComputeOperation<Data, Data>>>(&binding.operation)) {
            out.add_operation(*held, one.name);
        }
    }
    return out;
}

std::shared_ptr<ComputeMatrix> OperationsView::matrix() const
{
    auto out = ComputeMatrix::create();
    for (const auto& one : m_picked) {
        const auto& operation = one.forms.front().made->first.operation;
        const bool joined = join<Data, Data>(*out, one.name, operation)
            || join<Data, Eigen::MatrixXd>(*out, one.name, operation)
            || join<Data, Rows>(*out, one.name, operation)
            || join<Data, Kakshya::CompositeArray>(*out, one.name, operation)
            || join<Data, Kakshya::RegionGroup>(*out, one.name, operation)
            || join<Container, Container>(*out, one.name, operation)
            || join<Container, Eigen::MatrixXd>(*out, one.name, operation)
            || join<Container, Rows>(*out, one.name, operation)
            || join<Eigen::MatrixXd, Eigen::MatrixXd>(*out, one.name, operation)
            || join<Rows, Rows>(*out, one.name, operation)
            || join<Kakshya::RegionGroup, Kakshya::RegionGroup>(*out, one.name, operation)
            || join<Kakshya::RegionGroup, Data>(*out, one.name, operation)
            || join<Container, Segments>(*out, one.name, operation)
            || join<Segments, Segments>(*out, one.name, operation)
            || join<Segments, Data>(*out, one.name, operation)
            || join<Tensor, Tensor>(*out, one.name, operation)
            || join<Container, Assembly>(*out, one.name, operation)
            || join<Assembly, Assembly>(*out, one.name, operation)
            || join<Assembly, Container>(*out, one.name, operation);
        if (!joined) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime,
                "OperationsView: '{}' was left out of the matrix", one.name);
        }
    }
    return out;
}

std::shared_ptr<ComputationGrammar> OperationsView::grammar() const
{
    auto out = std::make_shared<ComputationGrammar>();
    for (size_t i = 0; i < m_picked.size(); ++i) {
        const auto& one = m_picked[i];
        const auto& binding = one.forms.front().made->first;
        ComputationGrammar::Rule rule;
        rule.name = one.name;
        rule.priority = static_cast<int>(m_picked.size() - i);
        rule.matcher = binding.matcher;
        rule.executor = binding.executor;
        rule.target = binding.target;
        rule.fitness = binding.fitness;
        rule.sticky = binding.sticky;
        rule.instance = binding.instance;
        rule.target_operation_type = binding.type;
        out->add_rule(std::move(rule));
    }
    return out;
}

std::any OperationsView::step(std::vector<Form>& forms, const std::any& previous, const std::any& material,
    AccessorTree& records)
{
    const auto form_taking = [&forms](std::type_index wanted) {
        return std::ranges::find_if(forms,
            [wanted](const Form& held) { return std::ranges::contains(held.entry.inputs, wanted); });
    };

    std::any given;
    std::vector<std::pair<size_t, size_t>> joined;
    auto form = form_taking(previous.type());
    if (form != forms.end()) {
        given = previous;
    } else {
        for (const std::type_index wanted : { std::type_index(material.type()), std::type_index(typeid(Datum<Container>)),
                 std::type_index(typeid(Datum<Data>)), std::type_index(typeid(Datum<Kakshya::RegionGroup>)),
                 std::type_index(typeid(Datum<Kakshya::Region>)), std::type_index(typeid(Datum<Segments>)) }) {
            form = form_taking(wanted);
            if (form != forms.end()) {
                given = as_input(wanted, material);
                if (given.has_value() && wanted == typeid(Datum<Data>)) {
                    joined = joined_spans(material);
                }
            }
            if (given.has_value()) {
                break;
            }
        }
    }

    if (!given.has_value()) {
        std::vector<OperationRegistry::Entry> entries;
        for (const auto& held : forms) {
            entries.push_back(held.entry);
        }
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
            "takes {}, and was given {}", taken_by(entries), data_name(previous.type()));
    }

    if (!form->made) {
        form->made = form->entry.make();
    }
    if (form != forms.begin()) {
        const auto& shown = forms.front().made->second;
        shown.refresh();
        form->made->second.refresh();
        copy_values(shown, form->made->second);
    }
    std::any answer = form->made->first.executor(given, ExecutionContext {});
    records = form->made->first.records(answer);
    carry(answer, given);
    if (!joined.empty()) {
        if (auto* group = std::any_cast<Datum<Kakshya::RegionGroup>>(&answer)) {
            group->facets.set(joined_from(), std::move(joined));
        } else if (auto* segments = std::any_cast<Datum<Segments>>(&answer)) {
            segments->facets.set(joined_from(), std::move(joined));
        }
    }
    return answer;
}

std::any OperationsView::run(const std::any& input)
{
    if (m_picked.empty()) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "OperationsView: nothing is picked");
    }
    m_results.clear();
    m_trees.clear();
    m_dirty = true;

    std::any datum = input;
    std::any material = input;
    for (auto& one : m_picked) {
        try {
            datum = step(one.forms, datum, material, m_records);
        } catch (const std::exception& e) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "{}: {}", one.name, e.what());
        }
        if (one.forms.front().entry.kind != OperationType::ANALYZER && is_material(datum)) {
            material = datum;
        }
        keep_numbers(one.name, datum);
        keep_results(one.name, datum);
    }
    return datum;
}

OperationsView::Ran OperationsView::run_chain(std::vector<std::pair<std::string, std::vector<Form>>> chain,
    std::vector<std::any> inputs)
{
    Ran ran;
    for (size_t i = 0; i < inputs.size(); ++i) {
        const bool last = i + 1 == inputs.size();
        std::any datum = inputs[i];
        std::any material = inputs[i];
        for (auto& [name, forms] : chain) {
            AccessorTree records;
            try {
                datum = step(forms, datum, material, records);
            } catch (const std::exception& e) {
                ran.failed = std::format("{}: {}", name, e.what());
                return ran;
            } catch (...) {
                ran.failed = name + " failed";
                return ran;
            }
            if (forms.front().entry.kind != OperationType::ANALYZER && is_material(datum)) {
                material = datum;
            }
            if (last) {
                ran.steps.emplace_back(name, datum, std::move(records));
            }
        }
        ran.answers.push_back(std::move(datum));
    }

    const auto written = [](const std::any& answer) {
        const auto* const tensor = std::any_cast<Datum<Tensor>>(&answer);
        return !tensor || !tensor->data || tensor->data->wait();
    };
    if (!std::ranges::all_of(ran.steps, [&](const auto& step) { return written(std::get<1>(step)); })
        || !std::ranges::all_of(ran.answers, written)) {
        ran.failed = "the device could not finish a result";
    }
    return ran;
}

void OperationsView::run_async(std::vector<std::any> inputs, Answered then)
{
    if (m_in_flight) {
        m_waiting.emplace_back(std::move(inputs), std::move(then));
        say(std::format("running, {} waiting", m_waiting.size()));
        return;
    }
    start(std::move(inputs), std::move(then));
}

void OperationsView::start(std::vector<std::any> inputs, Answered then)
{
    if (m_picked.empty()) {
        say("nothing is picked");
        return;
    }
    std::vector<std::pair<std::string, std::vector<Form>>> chain;
    for (auto& one : m_picked) {
        if (!one.running.made) {
            try {
                one.running.made = one.running.entry.make();
            } catch (const std::exception& e) {
                say(std::format("{} could not be made: {}", one.name, e.what()));
                MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "OperationsView: {}", m_said);
                return;
            }
        }
        const auto& shown = one.forms.front().made->second;
        shown.refresh();
        one.running.made->second.refresh();
        copy_values(shown, one.running.made->second);

        std::vector<Form> forms { one.running };
        for (size_t i = 1; i < one.forms.size(); ++i) {
            forms.push_back({ .entry = one.forms[i].entry });
        }
        chain.emplace_back(one.name, std::move(forms));
    }
    m_in_flight = true;
    say(std::format("running {}", m_picked.back().name));
    m_running.submit(std::async(std::launch::async,
                         [chain = std::move(chain), inputs = std::move(inputs)]() mutable {
                             return run_chain(std::move(chain), std::move(inputs));
                         }),
        [this, then = std::move(then)](Ran&& done) { land(std::move(done), then); });
}

void OperationsView::land(Ran&& done, const Answered& then)
{
    m_in_flight = false;
    m_results.clear();
    m_trees.clear();
    m_said.clear();
    m_dirty = true;
    for (auto& [name, datum, records] : done.steps) {
        keep_numbers(name, datum);
        m_records = std::move(records);
        keep_results(name, datum);
    }
    if (!done.failed.empty()) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime, "OperationsView: {}", done.failed);
        say(std::move(done.failed));
        return;
    }
    if (then) {
        then(std::move(done.answers));
    }
}

void OperationsView::hand_back()
{
    static_cast<void>(m_running.hand_back());
    if (!m_in_flight && !m_waiting.empty()) {
        auto [inputs, then] = std::move(m_waiting.front());
        m_waiting.pop_front();
        start(std::move(inputs), std::move(then));
    }
}

void OperationsView::keep_results(const std::string& name, const std::any& answer)
{
    AccessorTree tree { .name = name };

    using Lines = std::vector<std::vector<float>>;
    auto lines = std::make_shared<Lines>();
    if (const auto* data = std::any_cast<Datum<Data>>(&answer)) {
        for (const auto& variant : data->data) {
            auto copy = variant;
            const auto values = Kakshya::convert_variant<double>(copy);
            lines->emplace_back(values.begin(), values.end());
        }
    } else if (const auto* rows = std::any_cast<Datum<Rows>>(&answer)) {
        for (const auto& row : rows->data) {
            lines->emplace_back(row.begin(), row.end());
        }
    } else if (const auto* matrix = std::any_cast<Datum<Eigen::MatrixXd>>(&answer)) {
        for (Eigen::Index column = 0; column < matrix->data.cols(); ++column) {
            auto& line = lines->emplace_back();
            for (Eigen::Index row = 0; row < matrix->data.rows(); ++row) {
                line.push_back(static_cast<float>(matrix->data(row, column)));
            }
        }
    }
    if (!lines->empty()) {
        tree.add(accessor<Lines>([lines]() -> std::optional<Lines> { return *lines; }, {}, "output"));
    }

    if (const auto* group = std::any_cast<Datum<Kakshya::RegionGroup>>(&answer)) {
        using Spans = std::vector<std::pair<uint64_t, uint64_t>>;
        auto spans = std::make_shared<Spans>();
        for (const auto& region : group->data.regions) {
            if (!region.start_coordinates.empty() && !region.end_coordinates.empty()) {
                spans->emplace_back(region.start_coordinates[0], region.end_coordinates[0]);
            }
        }
        tree.add(accessor<Spans>([spans]() -> std::optional<Spans> { return *spans; }, {}, "regions"));
    }

    if (const auto* segments = std::any_cast<Datum<Segments>>(&answer)) {
        using Spans = std::vector<std::pair<uint64_t, uint64_t>>;
        auto spans = std::make_shared<Spans>();
        for (const auto& segment : segments->data) {
            const auto covered = segment.covered();
            if (!covered.start_coordinates.empty() && !covered.end_coordinates.empty()) {
                spans->emplace_back(covered.start_coordinates[0], covered.end_coordinates[0]);
            }
        }
        tree.add(accessor<Spans>([spans]() -> std::optional<Spans> { return *spans; }, {}, "segments"));
    }

    tree.trees = std::exchange(m_records, {}).trees;
    if (const auto* records = std::any_cast<Datum<Kakshya::CompositeArray>>(&answer)) {
        tree.trees.push_back(members(records->data));
    }
    m_trees.push_back(std::move(tree));
}

AccessorTree OperationsView::results(size_t picked) const
{
    AccessorTree out = picked < m_trees.size() ? m_trees[picked] : AccessorTree {};
    if (m_explain) {
        m_explain(out);
    }
    return out;
}

bool OperationsView::show_results(size_t picked)
{
    const AccessorTree tree = results(picked);
    if (tree.values.empty() && tree.trees.empty()) {
        say("nothing to show yet, apply first");
        return false;
    }

    m_result_window.reset();
    m_result_window = std::make_shared<TreeWindow>(tree, std::format("{} results", tree.name));
    return true;
}

void OperationsView::say(std::string message)
{
    m_said = std::move(message);
    m_dirty = true;
}

void OperationsView::build(const Kinesis::AABB2D& box)
{
    const bool moved = !(box.min == m_box.min && box.max == m_box.max);
    if (moved) {
        drop_config();
    }
    wipe();
    m_scrollbar.hide(m_surface);
    if (moved || !m_ground) {
        if (const auto ground = std::exchange(m_ground, std::nullopt)) {
            Forma::destroy(m_surface, *ground);
        }
        if (box.width() > 1.8F && box.height() > 1.8F) {
            m_ground = Pastelle::ground(m_surface, Pastelle::Paper { .base = m_look.ground, .shade = m_look.mottle, .thread = m_look.control });
        } else {
            m_ground = Pastelle::framed(m_surface, box, m_look.ground, m_look.ground, k_radius);
        }
    }
    m_box = box;
    m_built = true;

    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gutter = k_gutter * metrics.pixel;
    const float bar = box.min.y + 2.0F * (metrics.row + 8.0F * metrics.pixel.y) + metrics.gap.y + 1.2F * gutter.y;
    const float bottom = bar + gutter.y;
    const float grab = std::max(gutter.y, 8.0F * metrics.pixel.y);
    const auto dividing = [weak = weak_from_this()](float OperationsView::* share, bool across, float from, float length) {
        return [weak, share, across, from, length](glm::vec2 at) {
            if (const auto self = weak.lock()) {
                const float now = std::clamp(((across ? at.x : at.y) - from) / std::max(length, 1.0e-6F), 0.2F, 0.8F);
                if (now != (*self).*share) {
                    (*self).*share = now;
                    self->m_dirty = true;
                }
            }
        };
    };
    for (const auto& strip : { m_strip_across, m_strip_down, m_strip_stacked }) {
        if (strip) {
            m_surface.layer().set_visible(*strip, false);
        }
    }
    const auto draw_left = [this, &dividing, grab](const Kinesis::AABB2D& side) {
        if (m_adding) {
            draw_offers(side);
        } else if (m_results.empty()) {
            draw_picked(side);
        } else {
            const float split = side.min.y + m_down * side.height();
            draw_picked({ .min = { side.min.x, split }, .max = side.max });
            draw_results({ .min = side.min, .max = { side.max.x, split - 0.01F } });
            m_surface.drag_strip(m_strip_down,
                { .min = { side.min.x, split - 0.5F * grab }, .max = { side.max.x, split + 0.5F * grab } },
                dividing(&OperationsView::m_down, false, side.min.y, side.height()));
        }
    };

    if (box.width() / metrics.pixel.x < k_stacked_below) {
        const float tall = box.max.y - bottom;
        const float under = m_stacked * (tall - gutter.y);
        draw_left({ .min = { box.min.x, bottom + under + gutter.y }, .max = box.max });
        draw_config({ .min = { box.min.x, bottom }, .max = { box.max.x, bottom + under } });
        m_surface.drag_strip(m_strip_stacked,
            { .min = { box.min.x, bottom + under }, .max = { box.max.x, bottom + under + grab } },
            dividing(&OperationsView::m_stacked, false, bottom, tall));
    } else {
        const float split = box.min.x + box.width() * m_across;
        draw_left({ .min = { box.min.x, bottom }, .max = { split - 0.5F * gutter.x, box.max.y } });
        draw_config({ .min = { split + 0.5F * gutter.x, bottom }, .max = box.max });
        const float wide = std::max(gutter.x, 8.0F * metrics.pixel.x);
        m_surface.drag_strip(m_strip_across,
            { .min = { split - 0.5F * wide, bottom }, .max = { split + 0.5F * wide, box.max.y } },
            dividing(&OperationsView::m_across, true, box.min.x, box.width()));
    }
    draw_bar({ .min = box.min, .max = { box.max.x, bar } });
}

void OperationsView::press(const Kinesis::AABB2D& box, const std::string& content, const std::string& part,
    bool lit, std::function<void(OperationsView&)> act)
{
    const auto metrics = View::Metrics::of(m_surface);
    const uint32_t face = m_elements.emplace_back(Pastelle::framed(
        m_surface, box, lit ? m_look.chosen : m_look.control, lit ? m_look.chosen : m_look.edge, k_radius));
    m_surface.layer().set_interactive(face, true);

    const float inset = std::max(0.5F * (box.width() - metrics.width_of(content)), 0.0F);
    View::label(m_surface, metrics, m_elements,
        { .min = { box.min.x + inset, box.min.y }, .max = box.max }, content, lit ? m_look.on_chosen : m_look.text);

    m_surface.ctx().on_press(face, IO::MouseButtons::Left,
        [weak = weak_from_this(), act = std::move(act)](uint32_t, glm::vec2) {
            if (const auto self = weak.lock()) {
                act(*self);
                self->m_dirty = true;
            }
        });
    if (!part.empty()) {
        m_parts.add(part, box);
    }
}

void OperationsView::draw_offers(const Kinesis::AABB2D& box)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gutter = k_gutter * metrics.pixel;
    const float row = metrics.row + 8.0F * metrics.pixel.y;

    m_elements.push_back(Pastelle::framed(m_surface, box, k_clear, m_look.edge, k_radius));
    m_tip.hide(m_surface);
    const float top = box.max.y - gutter.y;
    const float close_wide = metrics.width_of("close") + gutter.x;
    press({ .min = { box.max.x - gutter.x - close_wide, top - row }, .max = { box.max.x - gutter.x, top } },
        "close", "close", false, [](OperationsView& self) {
            self.m_adding = false;
            self.m_warned.reset();
            self.m_said.clear();
        });
    View::label(m_surface, metrics, m_elements,
        { .min = { box.min.x + gutter.x, top - row }, .max = { box.max.x - 2.0F * gutter.x - close_wide, top } },
        "Add operation", m_look.heading);

    const Kinesis::AABB2D list { .min = { box.min.x + 0.5F * gutter.x, box.min.y + 0.5F * gutter.y },
        .max = { box.max.x - 0.5F * gutter.x, top - row - 0.5F * gutter.y } };

    const std::weak_ptr<OperationsView> weak = weak_from_this();
    const auto wheel = [weak](uint32_t, glm::vec2, double, double dy) {
        if (const auto self = weak.lock()) {
            self->scroll(dy > 0.0 ? -1 : 1);
        }
    };
    const uint32_t catcher = m_surface.layer().add(Forma::Element {}.with_name("operations_offers").with_bounds(list)).id();
    m_elements.push_back(catcher);
    m_surface.ctx().on_scroll(catcher, wheel);

    /* A heading, or under an open one an offer of its kind. */
    std::vector<std::pair<size_t, std::optional<size_t>>> lines;
    for (size_t category = 0; category < k_categories.size(); ++category) {
        const OperationType kind = k_categories[category].first;
        if (std::ranges::none_of(m_offers, [kind](const auto& forms) { return forms.front().kind == kind; })) {
            continue;
        }
        lines.emplace_back(category, std::nullopt);
        if (std::ranges::find(m_opened, kind) == m_opened.end()) {
            continue;
        }
        for (size_t offer = 0; offer < m_offers.size(); ++offer) {
            if (m_offers[offer].front().kind == kind) {
                lines.emplace_back(category, offer);
            }
        }
    }

    std::vector<bool> offers;
    offers.reserve(lines.size());
    for (const auto& line : lines) {
        offers.push_back(line.second.has_value());
    }
    const std::vector<bool> shaded = View::shaded_rows(offers);
    const glm::vec4 shade = glm::mix(m_look.ground, m_look.control, 0.55F);

    m_rows = lines.size();
    m_fit = static_cast<size_t>(std::max(std::floor(list.height() / row), 1.0F));
    m_first = std::min(m_first, m_rows > m_fit ? m_rows - m_fit : size_t { 0 });
    const bool over = m_rows > m_fit;
    const float bar = 8.0F * metrics.pixel.x;
    const float right = over ? list.max.x - bar - 2.0F * metrics.pixel.x : list.max.x;
    if (over) {
        const std::string span = std::format("{}-{} of {}, wheel for more", m_first + 1, m_first + m_fit, m_rows);
        const float from = box.max.x - 2.0F * gutter.x - close_wide - metrics.width_of(span);
        View::label(m_surface, metrics, m_elements,
            { .min = { from, top - row }, .max = { box.max.x - 2.0F * gutter.x - close_wide, top } }, span, m_look.faded);
    }

    float widest = 0.0F;
    for (const auto& forms : m_offers) {
        widest = std::max(widest, metrics.width_of(forms.front().name));
    }

    for (size_t i = m_first; i < std::min(m_first + m_fit, m_rows); ++i) {
        const auto [category, offer] = lines[i];
        const auto [kind, title] = k_categories[category];
        const float line_top = list.max.y - row * static_cast<float>(i - m_first);
        const Kinesis::AABB2D place { .min = { list.min.x, line_top - row + 2.0F * metrics.pixel.y }, .max = { right, line_top } };

        const bool warned = offer && m_warned == offer;
        const uint32_t face = m_elements.emplace_back(Pastelle::framed(m_surface, place,
            !offer       ? m_look.control
                : warned ? m_look.chosen_wash
                : shaded[i] ? shade
                            : k_clear,
            warned ? m_look.chosen_edge : k_clear, k_radius));
        m_surface.layer().set_interactive(face, true);
        m_surface.ctx().on_scroll(face, wheel);

        if (!offer) {
            const bool open = std::ranges::find(m_opened, kind) != m_opened.end();
            m_surface.ctx().on_press(face, IO::MouseButtons::Left, [weak, kind](uint32_t, glm::vec2) {
                if (const auto self = weak.lock()) {
                    if (std::erase(self->m_opened, kind) == 0) {
                        self->m_opened.push_back(kind);
                    }
                    self->m_dirty = true;
                }
            });
            const float at = place.min.x + 0.5F * gutter.x;
            const float wide = metrics.row * metrics.pixel.x / metrics.pixel.y;
            View::glyph(m_surface, m_elements, { .min = { at, place.min.y }, .max = { at + wide, place.max.y } },
                open ? std::span<const glm::vec2>(k_down_shape) : std::span<const glm::vec2>(k_play_shape));
            View::label(m_surface, metrics, m_elements,
                { .min = { at + wide, place.min.y }, .max = place.max }, std::string(title), m_look.heading);
            m_parts.add(std::format("category {}", title), place);
            continue;
        }

        const auto& entry = m_offers[*offer].front();
        const std::string says = std::format("{} takes {} and gives {}.{}", entry.name, taken_by(m_offers[*offer]), data_name(entry.output),
            entry.assets.empty() ? "" : entry.missing_assets().empty() ? " Its weights are there." : " Its weights are missing.");
        m_surface.ctx().on_enter(face, [weak, place, box, says](uint32_t) {
            if (const auto self = weak.lock()) {
                self->m_tip.show(self->m_surface, View::Metrics::of(self->m_surface), place, box, says);
            }
        });
        m_surface.ctx().on_leave(face, [weak](uint32_t) {
            if (const auto self = weak.lock()) {
                self->m_tip.hide(self->m_surface);
            }
        });
        m_surface.ctx().on_press(face, IO::MouseButtons::Left, [weak, picked = *offer](uint32_t, glm::vec2) {
            if (const auto self = weak.lock()) {
                self->pick_offer(picked);
                self->m_dirty = true;
            }
        });
        const float split = std::min(place.min.x + 2.0F * gutter.x + widest, place.min.x + place.width() * 0.6F);
        View::label(m_surface, metrics, m_elements,
            { .min = { place.min.x + 2.0F * gutter.x, place.min.y }, .max = { split, place.max.y } },
            entry.name, needs_assets(*offer) ? m_look.branch : m_look.text);
        View::label(m_surface, metrics, m_elements,
            { .min = { split + 0.5F * gutter.x, place.min.y }, .max = place.max },
            std::format("{} to {}{}", taken_by(m_offers[*offer]), data_name(entry.output),
                entry.assets.empty() ? "" : entry.missing_assets().empty() ? ", ready"
                                                                           : ", no weights"),
            m_look.faded);
        m_parts.add(std::format("offer {}", *offer), place);
    }

    if (!over) {
        return;
    }
    const Kinesis::AABB2D track { .min = { list.max.x - bar, list.max.y - row * static_cast<float>(m_fit) },
        .max = { list.max.x, list.max.y } };
    m_scrollbar.place(m_surface, track, m_first, m_rows, m_fit, [weak](size_t first) {
        if (const auto self = weak.lock(); self && self->m_first != first) {
            self->m_first = first;
            self->m_dirty = true;
        }
    });
    m_parts.add("scrollbar", track);
}

void OperationsView::scroll(int by)
{
    const size_t next = Kinesis::scroll_first(m_first, by, m_rows, m_fit);
    if (next != m_first) {
        m_first = next;
        m_dirty = true;
    }
}

void OperationsView::draw_picked(const Kinesis::AABB2D& box)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 pixel = metrics.pixel;
    const glm::vec2 gutter = k_gutter * pixel;
    const float row = metrics.row + 8.0F * pixel.y;

    m_elements.push_back(Pastelle::framed(m_surface, box, k_clear, m_look.edge, k_radius));
    const float top = box.max.y - gutter.y;
    press({ .min = { box.min.x + gutter.x, top - row },
              .max = { box.min.x + 2.0F * gutter.x + metrics.width_of("add operation"), top } },
        "add operation", "add", true, [](OperationsView& self) {
            self.m_adding = true;
            self.m_first = 0;
        });

    if (m_scope) {
        m_scope_drawn = m_scope();
        const float from = box.min.x + 2.0F * gutter.x + metrics.width_of("add operation") + metrics.gap.x;
        const Kinesis::AABB2D track { .min = { from, top - 0.75F * row }, .max = { box.max.x - gutter.x, top - 0.25F * row } };
        if (track.width() > 2.0F * metrics.pixel.x) {
            const float first = std::clamp(m_scope_drawn.first, 0.0F, 1.0F);
            const float last = std::clamp(m_scope_drawn.second, first, 1.0F);
            const float wide = track.width();
            const Kinesis::AABB2D part { .min = { track.min.x + first * wide, track.min.y },
                .max = { std::max(track.min.x + last * wide, track.min.x + first * wide + metrics.pixel.x), track.max.y } };
            m_elements.push_back(Pastelle::framed(m_surface, track, k_clear, m_look.edge, k_radius));
            m_elements.push_back(Pastelle::framed(m_surface, part, m_look.chosen, m_look.chosen, k_radius));
            m_parts.add("scope", track);
        }
    }

    if (m_picked.empty()) {
        View::label(m_surface, metrics, m_elements,
            { .min = { box.min.x + gutter.x, top - 2.0F * row - gutter.y }, .max = { box.max.x - gutter.x, top - row - gutter.y } },
            "Nothing added yet.", m_look.faded);
        return;
    }

    const float button = metrics.width_of("remove") + gutter.x;
    float at = box.min.x + gutter.x;
    const float buttons_top = box.min.y + 0.6F * gutter.y + row;
    const auto next = [&] {
        const Kinesis::AABB2D place { .min = { at, buttons_top - row }, .max = { at + button, buttons_top } };
        at += button + metrics.gap.x;
        return place;
    };
    press(next(), "up", "up", false, [](OperationsView& self) { self.move(self.m_chosen, -1); });
    press(next(), "down", "down", false, [](OperationsView& self) { self.move(self.m_chosen, 1); });
    press(next(), "remove", "remove", false, [](OperationsView& self) { self.remove(self.m_chosen); });

    const float tall = 2.0F * row;
    const float list_top = top - row - gutter.y;
    const auto room = static_cast<size_t>(std::max(std::floor((list_top - buttons_top - gutter.y) / tall), 1.0F));
    const size_t from = m_chosen < room ? 0 : m_chosen + 1 - room;
    const size_t end = std::min(from + room, m_picked.size());

    const float line_x = box.min.x + (k_gutter + k_dot) * pixel.x;
    const auto middle = [&](size_t i) { return list_top - tall * static_cast<float>(i - from) - 0.5F * row; };

    std::vector<float> segments;
    const auto segment = [&segments](glm::vec2 a, glm::vec2 b, const glm::vec4& color) {
        segments.insert(segments.end(), { a.x, a.y, b.x, b.y, color.r, color.g, color.b });
    };
    std::vector<std::pair<glm::vec2, glm::vec4>> dots;

    const std::weak_ptr<OperationsView> weak = weak_from_this();
    for (size_t i = from; i < end; ++i) {
        const Picked& one = m_picked[i];
        const float y = middle(i);
        const float line_top = y + 0.5F * row;
        const Kinesis::AABB2D place { .min = { box.min.x + 0.5F * gutter.x, line_top - tall + 2.0F * pixel.y },
            .max = { box.max.x - 0.5F * gutter.x, line_top } };

        const uint32_t face = m_elements.emplace_back(Pastelle::framed(m_surface, place,
            i == m_chosen ? m_look.chosen_wash : k_clear, i == m_chosen ? m_look.chosen_edge : k_clear, k_radius));
        m_surface.layer().set_interactive(face, true);
        m_surface.ctx().on_press(face, IO::MouseButtons::Left, [weak, i](uint32_t, glm::vec2) {
            if (const auto self = weak.lock()) {
                self->choose(i);
            }
        });
        m_parts.add(std::format("picked {}", i), place);

        if (i > from) {
            segment({ line_x, middle(i - 1) }, { line_x, y }, m_look.heading);
        }
        dots.emplace_back(glm::vec2 { line_x, y }, i == m_chosen ? m_look.chosen : m_look.faded);

        const float name_x = line_x + 14.0F * pixel.x;
        View::label(m_surface, metrics, m_elements,
            { .min = { name_x, line_top - row }, .max = { place.max.x, line_top } }, one.name, m_look.text);
        View::label(m_surface, metrics, m_elements,
            { .min = { name_x, line_top - tall }, .max = { place.max.x, line_top - row } },
            std::format("gives {}", data_name(one.forms.front().entry.output)), m_look.faded);
    }

    if (!segments.empty()) {
        m_lines = Forma::create_element<std::vector<float>>(
            m_surface, Forma::Geometry::tinted_lines(k_line_thickness), std::move(segments), Topology::LINE_LIST);
        m_surface.layer().set_interactive(m_lines.element.id, false);
        m_elements.push_back(m_lines.element.id);
    }
    for (const auto& [where, color] : dots) {
        m_elements.push_back(Pastelle::disc(m_surface, where, k_dot, color));
    }
}

void OperationsView::draw_results(const Kinesis::AABB2D& box)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gutter = k_gutter * metrics.pixel;
    m_elements.push_back(Pastelle::framed(m_surface, box, k_clear, m_look.edge, k_radius));

    const size_t shown = std::min<size_t>(m_results.size(), 4);
    const float tall = box.height() / static_cast<float>(shown);
    const std::array<glm::vec4, 4> colors { m_look.chosen, m_look.branch, m_look.heading, m_look.text };

    m_curves.clear();
    for (size_t i = 0; i < shown; ++i) {
        const Series& series = m_results[i];
        const float top = box.max.y - tall * static_cast<float>(i);
        View::label(m_surface, metrics, m_elements,
            { .min = { box.min.x + gutter.x, top - metrics.row - gutter.y }, .max = { box.max.x - gutter.x, top - 0.5F * gutter.y } },
            series.says, m_look.faded);

        const Kinesis::AABB2D plot { .min = { box.min.x + gutter.x, top - tall + 0.5F * gutter.y },
            .max = { box.max.x - gutter.x, top - metrics.row - 1.5F * gutter.y } };
        const float range = series.high > series.low ? series.high - series.low : 1.0F;
        std::vector<float> segments;
        for (size_t line = 0; line < series.lines.size(); ++line) {
            const auto& values = series.lines[line];
            const glm::vec4& color = colors[line % colors.size()];
            const auto at = [&](size_t point) {
                const float across = values.size() > 1 ? static_cast<float>(point) / static_cast<float>(values.size() - 1) : 0.5F;
                return glm::vec2 { plot.min.x + across * plot.width(),
                    plot.min.y + (values[point] - series.low) / range * plot.height() };
            };
            for (size_t point = 1; point < values.size(); ++point) {
                const glm::vec2 from = at(point - 1);
                const glm::vec2 to = at(point);
                segments.insert(segments.end(), { from.x, from.y, to.x, to.y, color.r, color.g, color.b });
            }
        }
        if (!segments.empty()) {
            auto curve = Forma::create_element<std::vector<float>>(
                m_surface, Forma::Geometry::tinted_lines(1.5F), std::move(segments), Topology::LINE_LIST);
            m_surface.layer().set_interactive(curve.element.id, false);
            m_elements.push_back(curve.element.id);
            m_curves.push_back(std::move(curve));
        }
    }
}

void OperationsView::draw_bar(const Kinesis::AABB2D& box)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gutter = k_gutter * metrics.pixel;
    const float row = metrics.row + 8.0F * metrics.pixel.y;

    m_elements.push_back(Pastelle::framed(m_surface, box, k_clear, m_look.edge, k_radius));

    const float top = box.max.y - 0.6F * gutter.y;
    float at = box.min.x + gutter.x;
    const auto next = [&](const std::string& text) {
        const float wide = metrics.width_of(text) + gutter.x;
        const Kinesis::AABB2D place { .min = { at, top - row }, .max = { at + wide, top } };
        at += wide + metrics.gap.x;
        return place;
    };

    constexpr std::array<std::pair<OperationsAs, std::string_view>, 3> kinds { {
        { OperationsAs::Pipeline, "pipeline" },
        { OperationsAs::Matrix, "matrix" },
        { OperationsAs::Grammar, "grammar" },
    } };
    for (const auto& [as, name] : kinds) {
        press(next(std::string(name)), std::string(name), std::string(name), m_as == as,
            [as](OperationsView& self) { self.run_as(as); });
    }

    at += gutter.x;
    if (!m_picked.empty()) {
        press(next("results"), "results", "results", false,
            [](OperationsView& self) { static_cast<void>(self.show_results(self.m_chosen)); });
    }
    if (m_warned) {
        press(next("add anyway"), "add anyway", "add anyway", true, [](OperationsView& self) {
            if (self.m_warned) {
                static_cast<void>(self.add(*self.m_warned));
            }
        });
    }
    for (const auto& action : m_actions) {
        press(next(action.name), action.name, action.name, action.on, [run = action.run](OperationsView&) {
            if (run) {
                run();
            }
        });
    }

    const float lower = top - row - metrics.gap.y;
    View::label(m_surface, metrics, m_elements,
        { .min = { box.min.x + gutter.x, lower - row }, .max = { box.max.x - gutter.x, lower } },
        m_said.empty() ? std::string(" ") : m_said, m_look.branch);
}

void OperationsView::draw_config(const Kinesis::AABB2D& box)
{
    const std::string wanted = m_chosen < m_picked.size() ? m_picked[m_chosen].name : std::string {};
    if (wanted != m_config_of) {
        drop_config();
    }
    const bool resized = box.min != m_config_box.min || box.max != m_config_box.max;
    m_config_box = box;
    if (wanted.empty()) {
        const auto metrics = View::Metrics::of(m_surface);
        m_elements.push_back(Pastelle::framed(m_surface, box, k_clear, m_look.edge, k_radius));
        const glm::vec2 gutter = k_gutter * metrics.pixel;
        View::label(m_surface, metrics, m_elements,
            { .min = { box.min.x + gutter.x, box.max.y - gutter.y - metrics.row }, .max = box.max - gutter },
            "Its configs show here.", m_look.faded);
        return;
    }
    if (!m_config) {
        m_config = std::make_shared<ConfigView>(m_surface, controls(m_chosen));
        m_config->build(box);
        m_config_of = wanted;
    } else if (resized) {
        m_config->clear();
        m_config->build(box);
    }
}

void OperationsView::drop_config()
{
    if (m_config) {
        m_config->clear();
        m_config.reset();
    }
    m_config_of.clear();
}

void OperationsView::set_actions(std::vector<ConfigAction> actions)
{
    m_actions = std::move(actions);
    m_dirty = true;
}

void OperationsView::follow()
{
    if (!m_built) {
        return;
    }
    if (m_scope && m_scope() != m_scope_drawn) {
        m_dirty = true;
    }
    if (std::exchange(m_dirty, false)) {
        build(m_box);
    }
    if (m_config) {
        m_config->follow();
    }
}

void OperationsView::set_scope(Scope scope)
{
    m_scope = std::move(scope);
    m_dirty = true;
}

std::optional<Kinesis::AABB2D> OperationsView::area(std::string_view part) const
{
    return m_parts.at(part);
}

void OperationsView::clear()
{
    drop_config();
    wipe();
    m_scrollbar.remove(m_surface);
    for (auto* strip : { &m_strip_across, &m_strip_down, &m_strip_stacked }) {
        if (const auto id = std::exchange(*strip, std::nullopt)) {
            Forma::destroy(m_surface, *id);
        }
    }
    if (const auto ground = std::exchange(m_ground, std::nullopt)) {
        Forma::destroy(m_surface, *ground);
    }
}

void OperationsView::wipe()
{
    m_tip.hide(m_surface);
    m_surface.destroy(m_elements);
    m_parts.clear();
    m_built = false;
}

// =============================================================================
// Window
// =============================================================================

struct OperationsWindow::State {
    Forma::Surface surface;
    std::shared_ptr<OperationsView> view;
    glm::uvec2 built {};
    uint32_t anchor {};

    void tick()
    {
        view->hand_back();
        const auto extent = surface.extent();
        if (!surface.is_open() || extent.x == 0 || extent.y == 0) {
            return;
        }
        if (extent != built) {
            built = extent;
            const glm::vec2 margin = 2.0F * k_gutter / glm::vec2(extent);
            view->build({ .min = glm::vec2(-1.0F) + margin, .max = glm::vec2(1.0F) - margin });
        }
        view->follow();
    }
};

OperationsWindow::OperationsWindow(std::shared_ptr<const OperationRegistry> registry,
    std::vector<ConfigAction> actions, const std::string& title, OperationsView::Explain explain)
{
    static uint64_t next {};
    const uint64_t number = next++;
    auto surface = Forma::create_surface(
        Core::WindowCreateInfo { .title = number ? std::format("{} ({})", title, number + 1) : title, .width = 1500, .height = 900 },
        std::format("operations_view_{}", number));
    m_state = std::make_shared<State>(State { .surface = surface,
        .view = std::make_shared<OperationsView>(surface, std::move(registry), std::move(actions), std::move(explain)) });
    m_state->anchor = m_state->surface.each_frame("operations_window", [weak = std::weak_ptr<State>(m_state)] {
        if (const auto state = weak.lock()) {
            state->tick();
        }
    });
}

OperationsWindow::~OperationsWindow()
{
    if (Forma::is_initialized()) {
        m_state->surface.request_close();
    }
}

const std::shared_ptr<OperationsView>& OperationsWindow::view() const
{
    return m_state->view;
}

bool OperationsWindow::open() const
{
    return m_state->surface.is_open();
}

} // namespace MayaFlux::Yantra::Common
