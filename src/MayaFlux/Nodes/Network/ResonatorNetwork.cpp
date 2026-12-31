#include "ResonatorNetwork.hpp"

#include "MayaFlux/Kinesis/Discrete/Coefficients.hpp"
#include "MayaFlux/Nodes/Filters/IIR.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Nodes::Network {

//-----------------------------------------------------------------------------
// Preset tables
//-----------------------------------------------------------------------------

namespace {

    struct FormantEntry {
        double frequency;
        double q;
    };

    /*
     * Source: Peterson & Barney (1952) / Hillenbrand et al. (1995) averaged values.
     * Five formants; lower formants have broader absolute bandwidths modelled by
     * lower Q. Q approximated as F / BW with BW ≈ 50–80 Hz for F1, scaling upward.
     */
    const FormantEntry k_vowel_a[] = {
        { .frequency = 800.0, .q = 16.0 },
        { .frequency = 1200.0, .q = 30.0 },
        { .frequency = 2500.0, .q = 55.0 },
        { .frequency = 3500.0, .q = 70.0 },
        { .frequency = 4500.0, .q = 90.0 },
    };

    const FormantEntry k_vowel_e[] = {
        { .frequency = 400.0, .q = 10.0 },
        { .frequency = 2000.0, .q = 45.0 },
        { .frequency = 2600.0, .q = 55.0 },
        { .frequency = 3500.0, .q = 70.0 },
        { .frequency = 4500.0, .q = 90.0 },
    };

    const FormantEntry k_vowel_i[] = {
        { .frequency = 270.0, .q = 7.0 },
        { .frequency = 2300.0, .q = 50.0 },
        { .frequency = 3000.0, .q = 60.0 },
        { .frequency = 3500.0, .q = 70.0 },
        { .frequency = 4500.0, .q = 90.0 },
    };

    const FormantEntry k_vowel_o[] = {
        { .frequency = 500.0, .q = 12.0 },
        { .frequency = 900.0, .q = 22.0 },
        { .frequency = 2500.0, .q = 55.0 },
        { .frequency = 3500.0, .q = 70.0 },
        { .frequency = 4500.0, .q = 90.0 },
    };

    const FormantEntry k_vowel_u[] = {
        { .frequency = 300.0, .q = 8.0 },
        { .frequency = 800.0, .q = 20.0 },
        { .frequency = 2300.0, .q = 50.0 },
        { .frequency = 3500.0, .q = 70.0 },
        { .frequency = 4500.0, .q = 90.0 },
    };

    constexpr size_t k_preset_formant_count = 5;

} // namespace

//-----------------------------------------------------------------------------
// Static helper
//-----------------------------------------------------------------------------

void ResonatorNetwork::preset_to_vectors(FormantPreset preset,
    size_t n,
    std::vector<double>& out_freqs,
    std::vector<double>& out_qs)
{
    const FormantEntry* table = nullptr;

    switch (preset) {
    case FormantPreset::VOWEL_A:
        table = k_vowel_a;
        break;
    case FormantPreset::VOWEL_E:
        table = k_vowel_e;
        break;
    case FormantPreset::VOWEL_I:
        table = k_vowel_i;
        break;
    case FormantPreset::VOWEL_O:
        table = k_vowel_o;
        break;
    case FormantPreset::VOWEL_U:
        table = k_vowel_u;
        break;
    default:
        break;
    }

    out_freqs.resize(n, 440.0);
    out_qs.resize(n, 10.0);

    if (!table) {
        return;
    }

    const size_t defined = std::min(n, k_preset_formant_count);
    for (size_t i = 0; i < defined; ++i) {
        out_freqs[i] = table[i].frequency;
        out_qs[i] = table[i].q;
    }
}

//-----------------------------------------------------------------------------
// Construction
//-----------------------------------------------------------------------------

ResonatorNetwork::ResonatorNetwork(size_t num_resonators,
    FormantPreset preset)
    : m_controls(declare_controls<ResonatorControls>())
{
    set_output_mode(OutputMode::AUDIO_SINK);
    std::vector<double> freqs, qs;
    preset_to_vectors(preset, num_resonators, freqs, qs);
    build_resonators(freqs, qs);
}

ResonatorNetwork::ResonatorNetwork(const std::vector<double>& frequencies,
    const std::vector<double>& q_values)
    : m_controls(declare_controls<ResonatorControls>())
{
    set_output_mode(OutputMode::AUDIO_SINK);
    if (frequencies.size() != q_values.size()) {
        error<std::invalid_argument>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork: frequencies and q_values vectors must have equal length");
    }
    build_resonators(frequencies, q_values);
}

//-----------------------------------------------------------------------------
// Internal construction helpers
//-----------------------------------------------------------------------------

void ResonatorNetwork::build_resonators(const std::vector<double>& frequencies,
    const std::vector<double>& qs)
{
    m_resonators.clear();
    m_resonators.reserve(frequencies.size());

    for (size_t i = 0; i < frequencies.size(); ++i) {
        ResonatorNode r;
        r.frequency = std::clamp(frequencies[i], 1.0, m_sample_rate * 0.5 - 1.0);
        r.q = std::clamp(qs[i], 0.1, 1000.0);
        r.gain = 1.0;
        r.last_output = 0.0;
        r.index = i;
        r.filter = std::make_shared<Filters::IIR>(
            std::vector<double> { 1.0, 0.0, 0.0 },
            std::vector<double> { 0.0, 0.0, 0.0 });
        compute_biquad(r);
        m_resonators.push_back(std::move(r));
    }

    m_norm_factor.store(1.0 / std::sqrt(static_cast<double>(m_resonators.size())), std::memory_order_release);
}

void ResonatorNetwork::compute_biquad(ResonatorNode& r)
{
    const auto biquad = Kinesis::Discrete::biquad_bandpass(r.frequency, r.q, m_sample_rate);

    r.filter->setACoefficients({ 1.0, biquad.a1, biquad.a2 });
    r.filter->setBCoefficients({ biquad.b0, biquad.b1, biquad.b2 });
    r.filter->reset();
}

//-----------------------------------------------------------------------------
// NodeNetwork interface
//-----------------------------------------------------------------------------

void ResonatorNetwork::process_batch(unsigned int num_samples)
{
    if (m_resonators.empty()) {
        while (m_audio_buffer_lock.test_and_set(std::memory_order_acquire))
            std::this_thread::yield();

        m_last_audio_buffer.assign(num_samples, 0.0);
        m_audio_buffer_lock.clear(std::memory_order_release);
        return;
    }

    update_mapped_parameters();
    refresh_controls();
    apply_controls();

    thread_local std::vector<double> scratch;
    scratch.assign(num_samples, 0.0);

    const double norm = m_norm_factor.load(std::memory_order_acquire);

    m_node_buffers.resize(m_resonators.size());
    for (auto& nb : m_node_buffers) {
        nb.clear();
        nb.reserve(num_samples);
    }

    thread_local std::vector<std::optional<std::span<const double>>> net_exc_bufs;
    net_exc_bufs.clear();
    if (m_network_exciter) {
        net_exc_bufs.reserve(m_resonators.size());
        for (size_t ri = 0; ri < m_resonators.size(); ++ri)
            net_exc_bufs.push_back(m_network_exciter->get_node_audio_buffer(ri));
    }

    for (size_t s = 0; s < num_samples; ++s) {
        std::optional<double> shared;
        for (size_t ri = 0; ri < m_resonators.size(); ++ri) {
            auto& r = m_resonators[ri];
            double excitation = 0.0;

            if (r.exciter) {
                excitation = r.exciter->process_sample(0.0);
            } else if (!net_exc_bufs.empty() && net_exc_bufs[ri] && s < net_exc_bufs[ri]->size()) {
                excitation = (*net_exc_bufs[ri])[s];
            } else if (m_exciter) {
                if (!shared) {
                    shared = m_exciter->process_sample(0.0);
                }
                excitation = *shared;
            }

            const double out = r.filter->process_sample(excitation) * r.gain;
            r.last_output = out;
            m_node_buffers[ri].push_back(out);
            scratch[s] += out * norm;
        }
    }

    while (m_audio_buffer_lock.test_and_set(std::memory_order_acquire))
        std::this_thread::yield();

    m_last_audio_buffer.assign(scratch.begin(), scratch.end());
    apply_output_scale();
    m_audio_buffer_lock.clear(std::memory_order_release);
}

std::optional<std::vector<double>> ResonatorNetwork::get_audio_buffer() const
{
    if (m_last_audio_buffer.empty()) {
        return std::nullopt;
    }
    return m_last_audio_buffer;
}

std::optional<double> ResonatorNetwork::get_node_output(size_t index) const
{
    if (index >= m_resonators.size()) {
        return std::nullopt;
    }
    return m_resonators[index].last_output;
}

std::optional<std::span<const double>> ResonatorNetwork::get_node_audio_buffer(size_t index) const
{
    if (index >= m_node_buffers.size() || m_node_buffers[index].empty())
        return std::nullopt;
    return std::span<const double>(m_node_buffers[index]);
}

//-----------------------------------------------------------------------------
// Parameter mappings
//-----------------------------------------------------------------------------

void ResonatorNetwork::map_parameter(const std::string& param_name,
    const std::shared_ptr<Node>& source,
    MappingMode mode)
{
    unmap_parameter(param_name);

    ParameterMapping m;
    m.param_name = param_name;
    m.mode = mode;
    m.param_hash = parameter_hash(param_name);
    m.broadcast_source = source;
    m_parameter_mappings.push_back(std::move(m));
}

void ResonatorNetwork::map_parameter(const std::string& param_name,
    const std::shared_ptr<NodeNetwork>& source_network)
{
    unmap_parameter(param_name);

    ParameterMapping m;
    m.param_name = param_name;
    m.mode = MappingMode::ONE_TO_ONE;
    m.param_hash = parameter_hash(param_name);
    m.network_source = source_network;
    m_parameter_mappings.push_back(std::move(m));
}

void ResonatorNetwork::unmap_parameter(const std::string& param_name)
{
    std::erase_if(m_parameter_mappings,
        [&](const auto& m) { return m.param_name == param_name; });
}

void ResonatorNetwork::update_mapped_parameters()
{
    for (const auto& mapping : m_parameter_mappings) {
        const ParameterKey key { mapping.param_name, mapping.param_hash };
        if (mapping.mode == MappingMode::BROADCAST && mapping.broadcast_source) {
            apply_broadcast_parameter(
                key,
                mapping.broadcast_source->get_last_output());
        } else if (mapping.mode == MappingMode::ONE_TO_ONE && mapping.network_source) {
            apply_one_to_one_parameter(key, mapping.network_source);
        }
    }
}

void ResonatorNetwork::apply_controls()
{
    const auto each = [this](Control& control, auto&& broadcast, auto&& element) {
        if (!control.due()) {
            return;
        }
        control.settle();

        if (!control.per_element()) {
            broadcast(control.value());
            return;
        }

        const size_t count = std::min(m_resonators.size(), control.element_count());
        for (size_t index = 0; index < count; ++index) {
            if (const auto value = control.at(index)) {
                element(index, *value);
            }
        }
    };

    each(
        m_controls.frequency,
        [this](double value) { apply_all_frequencies(value); },
        [this](size_t index, double value) { set_frequency(index, value); });
    each(
        m_controls.q,
        [this](double value) { apply_all_q(value); },
        [this](size_t index, double value) { set_q(index, value); });
    each(
        m_controls.gain,
        [this](double value) {
            for (auto& resonator : m_resonators) {
                resonator.gain = value;
            }
        },
        [this](size_t index, double value) { m_resonators[index].gain = value; });
    each(
        m_controls.retune,
        [this](double value) {
            for (size_t index = 0; index < m_resonators.size(); ++index) {
                retune(index, value);
            }
        },
        [this](size_t index, double value) { retune(index, value); });
    each(
        m_controls.decay,
        [this](double value) {
            for (size_t index = 0; index < m_resonators.size(); ++index) {
                set_decay(index, value);
            }
        },
        [this](size_t index, double value) { set_decay(index, value); });
}

void ResonatorNetwork::apply_broadcast_parameter(ParameterKey param, double value)
{
    if (param.matches("frequency")) {
        apply_all_frequencies(value);
    } else if (param.matches("q")) {
        apply_all_q(value);
    } else if (param.matches("gain")) {
        for (auto& r : m_resonators) {
            r.gain = value;
        }
    } else if (param.matches("scale")) {
        m_output_scale = std::max(0.0, value);
    } else if (param.matches("retune")) {
        for (size_t i = 0; i < m_resonators.size(); ++i) {
            retune(i, value);
        }
    } else if (param.matches("decay")) {
        for (size_t i = 0; i < m_resonators.size(); ++i) {
            set_decay(i, value);
        }
    }
}

void ResonatorNetwork::apply_one_to_one_parameter(ParameterKey param,
    const std::shared_ptr<NodeNetwork>& source)
{
    const size_t count = std::min(m_resonators.size(), source->get_node_count());

    for (size_t i = 0; i < count; ++i) {
        const auto val = source->get_node_output(i);
        if (!val.has_value()) {
            continue;
        }
        if (param.matches("frequency")) {
            set_frequency(i, *val);
        } else if (param.matches("q")) {
            set_q(i, *val);
        } else if (param.matches("gain")) {
            m_resonators[i].gain = *val;
        } else if (param.matches("retune")) {
            retune(i, *val);
        } else if (param.matches("decay")) {
            set_decay(i, *val);
        }
    }
}

//-----------------------------------------------------------------------------
// Excitation control
//-----------------------------------------------------------------------------

void ResonatorNetwork::set_exciter(const std::shared_ptr<Node>& exciter)
{
    m_exciter = exciter;
}

void ResonatorNetwork::clear_exciter()
{
    m_exciter = nullptr;
}

void ResonatorNetwork::set_resonator_exciter(size_t index, const std::shared_ptr<Node>& exciter)
{
    if (index >= m_resonators.size()) {
        error<std::out_of_range>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork::set_resonator_exciter: index out of range (index={}, resonator_count={})", index, m_resonators.size());
    }
    m_resonators[index].exciter = exciter;
}

void ResonatorNetwork::clear_resonator_exciter(size_t index)
{
    if (index >= m_resonators.size()) {
        error<std::out_of_range>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork::clear_resonator_exciter: index out of range (index={}, resonator_count={})", index, m_resonators.size());
    }
    m_resonators[index].exciter = nullptr;
}

void ResonatorNetwork::set_network_exciter(const std::shared_ptr<NodeNetwork>& network)
{
    m_network_exciter = network;
}

void ResonatorNetwork::clear_network_exciter()
{
    m_network_exciter = nullptr;
}

//-----------------------------------------------------------------------------
// Per-resonator parameter control
//-----------------------------------------------------------------------------

void ResonatorNetwork::set_frequency(size_t index, double frequency)
{
    if (index >= m_resonators.size()) {
        error<std::out_of_range>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork::set_frequency: index out of range (index={}, resonator_count={})", index, m_resonators.size());
    }
    auto& r = m_resonators[index];
    r.frequency = std::clamp(frequency, 1.0, m_sample_rate * 0.5 - 1.0);
    compute_biquad(r);
}

void ResonatorNetwork::set_q(size_t index, double q)
{
    if (index >= m_resonators.size()) {
        error<std::out_of_range>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork::set_q: index out of range (index={}, resonator_count={})", index, m_resonators.size());
    }
    auto& r = m_resonators[index];
    r.q = std::clamp(q, 0.1, 1000.0);
    compute_biquad(r);
}

void ResonatorNetwork::set_resonator_gain(size_t index, double gain)
{
    if (index >= m_resonators.size()) {
        error<std::out_of_range>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork::set_resonator_gain: index out of range (index={}, resonator_count={})", index, m_resonators.size());
    }
    m_resonators[index].gain = gain;
}

void ResonatorNetwork::retune(size_t index, double frequency)
{
    if (index >= m_resonators.size()) {
        error<std::out_of_range>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork::retune: index out of range (index={}, resonator_count={})", index, m_resonators.size());
    }
    auto& r = m_resonators[index];
    r.frequency = std::clamp(frequency, 1.0, m_sample_rate * 0.5 - 1.0);
    write_biquad_in_place(r);
}

void ResonatorNetwork::set_decay(size_t index, double seconds)
{
    if (index >= m_resonators.size()) {
        error<std::out_of_range>(Journal::Component::Nodes, Journal::Context::NodeProcessing, std::source_location::current(),
            "ResonatorNetwork::set_decay: index out of range (index={}, resonator_count={})", index, m_resonators.size());
    }
    auto& r = m_resonators[index];

    r.q = Kinesis::Discrete::q_from_decay(r.frequency, seconds, m_sample_rate);
    write_biquad_in_place(r);
}

void ResonatorNetwork::retune(std::span<const double> frequencies)
{
    const size_t count = std::min(frequencies.size(), m_resonators.size());
    for (size_t i = 0; i < count; ++i) {
        retune(i, frequencies[i]);
    }
}

void ResonatorNetwork::set_decay(std::span<const double> seconds)
{
    const size_t count = std::min(seconds.size(), m_resonators.size());
    for (size_t i = 0; i < count; ++i) {
        set_decay(i, seconds[i]);
    }
}

void ResonatorNetwork::set_resonator_gain(std::span<const double> gains)
{
    const size_t count = std::min(gains.size(), m_resonators.size());
    for (size_t i = 0; i < count; ++i) {
        m_resonators[i].gain = gains[i];
    }
}

void ResonatorNetwork::write_biquad_in_place(ResonatorNode& r)
{
    const auto biquad = Kinesis::Discrete::biquad_bandpass(r.frequency, r.q, m_sample_rate);

    auto a = r.filter->edit_feedback_coefs();
    auto b = r.filter->edit_feedforward_coefs();

    a[0] = biquad.a1;
    a[1] = biquad.a2;
    b[0] = biquad.b0;
    b[1] = biquad.b1;
    b[2] = biquad.b2;
}

//-----------------------------------------------------------------------------
// Network-wide control
//-----------------------------------------------------------------------------

void ResonatorNetwork::apply_all_frequencies(double frequency)
{
    for (size_t i = 0; i < m_resonators.size(); ++i) {
        set_frequency(i, frequency);
    }
}

void ResonatorNetwork::apply_all_q(double q)
{
    for (size_t i = 0; i < m_resonators.size(); ++i) {
        set_q(i, q);
    }
}

void ResonatorNetwork::apply_preset(FormantPreset preset)
{
    std::vector<double> freqs, qs;
    preset_to_vectors(preset, m_resonators.size(), freqs, qs);

    for (size_t i = 0; i < m_resonators.size(); ++i) {
        m_resonators[i].frequency = freqs[i];
        m_resonators[i].q = qs[i];
        compute_biquad(m_resonators[i]);
    }
}

//-----------------------------------------------------------------------------
// Metadata
//-----------------------------------------------------------------------------

std::unordered_map<std::string, std::string> ResonatorNetwork::get_metadata() const
{
    auto meta = NodeNetwork::get_metadata();

    meta["num_resonators"] = std::to_string(m_resonators.size());
    meta["sample_rate"] = std::to_string(m_sample_rate) + " Hz";

    for (const auto& r : m_resonators) {
        const std::string prefix = "resonator_" + std::to_string(r.index) + "_";
        meta[prefix + "freq"] = std::to_string(r.frequency) + " Hz";
        meta[prefix + "q"] = std::to_string(r.q);
        meta[prefix + "gain"] = std::to_string(r.gain);
    }

    return meta;
}

std::vector<NetworkFeed> ResonatorNetwork::get_feeds() const
{
    auto feeds = NodeNetwork::get_feeds();
    for (const auto& mapping : m_parameter_mappings)
        feeds.push_back({ .member = control_called(mapping.param_name), .node = mapping.broadcast_source, .network = mapping.network_source, .element = {} });
    if (m_exciter || m_network_exciter)
        feeds.push_back({ .exciter = true, .node = m_network_exciter ? nullptr : m_exciter, .network = m_network_exciter, .element = {} });
    for (size_t i = 0; i < m_resonators.size(); ++i) {
        if (m_resonators[i].exciter)
            feeds.push_back({ .exciter = true, .node = m_resonators[i].exciter, .network = {}, .element = i });
    }
    return feeds;
}

} // namespace MayaFlux::Nodes::Network
