#include "Impulse.hpp"

namespace MayaFlux::Nodes::Generator {

Impulse::Impulse(float frequency, double amplitude, float offset)
    : m_offset(offset)
    , m_frequency_modulator(nullptr)
    , m_amplitude_modulator(nullptr)
    , m_impulse_occurred(false)
{
    m_amplitude = amplitude;
    m_frequency = frequency;
    update_phase_increment(frequency);
}

Impulse::Impulse(const std::shared_ptr<Node>& frequency_modulator, float frequency, double amplitude, float offset)
    : m_offset(offset)
    , m_frequency_modulator(frequency_modulator)
    , m_amplitude_modulator(nullptr)
    , m_impulse_occurred(false)
{
    m_amplitude = amplitude;
    m_frequency = frequency;
    update_phase_increment(frequency);
}

Impulse::Impulse(float frequency, const std::shared_ptr<Node>& amplitude_modulator, double amplitude, float offset)
    : m_offset(offset)
    , m_frequency_modulator(nullptr)
    , m_amplitude_modulator(amplitude_modulator)
    , m_impulse_occurred(false)
{
    m_amplitude = amplitude;
    m_frequency = frequency;
    update_phase_increment(frequency);
}

Impulse::Impulse(const std::shared_ptr<Node>& frequency_modulator, const std::shared_ptr<Node>& amplitude_modulator,
    float frequency, double amplitude, float offset)
    : m_offset(offset)
    , m_frequency_modulator(frequency_modulator)
    , m_amplitude_modulator(amplitude_modulator)
    , m_impulse_occurred(false)
{
    m_amplitude = amplitude;
    m_frequency = frequency;
    update_phase_increment(frequency);
}

void Impulse::set_frequency(float frequency)
{
    m_frequency = frequency;
    update_phase_increment(frequency);
}

void Impulse::refresh_timing()
{
    update_phase_increment(m_frequency);
}

void Impulse::update_phase_increment(double frequency)
{
    m_phase_inc = std::max<double>(frequency, 0.0) / (double)m_timing_rate;
}

void Impulse::set_frequency_modulator(const std::shared_ptr<Node>& modulator)
{
    release_modulator(m_frequency_modulator);
    m_frequency_modulator = modulator;
    adopt_modulator(m_frequency_modulator);
}

void Impulse::set_amplitude_modulator(const std::shared_ptr<Node>& modulator)
{
    release_modulator(m_amplitude_modulator);
    m_amplitude_modulator = modulator;
    adopt_modulator(m_amplitude_modulator);
}

void Impulse::clear_modulators()
{
    release_modulator(m_frequency_modulator);
    release_modulator(m_amplitude_modulator);
    m_frequency_modulator = nullptr;
    m_amplitude_modulator = nullptr;
}

double Impulse::process_sample(double input)
{
    double output = 0.0;
    m_impulse_occurred = false;

    double effective_freq = m_frequency;
    if (m_frequency_modulator) {
        atomic_inc_modulator_count(m_frequency_modulator->m_modulator_count, 1);
        uint32_t state = m_frequency_modulator->m_state.load();
        if (state & Nodes::NodeState::PROCESSED) {
            effective_freq += m_frequency_modulator->get_last_output();
        } else {
            effective_freq += m_frequency_modulator->process_sample(0.F);
            atomic_add_flag(m_frequency_modulator->m_state, Nodes::NodeState::PROCESSED);
        }

        if (effective_freq <= 0) {
            effective_freq = 0.001;
        }
        update_phase_increment(effective_freq);
    }

    if (m_phase < m_phase_inc) {
        output = 1.0;
        m_impulse_occurred = true;
    } else {
        output = 0.0;
    }

    double current_amplitude = m_amplitude;
    if (m_amplitude_modulator) {
        atomic_inc_modulator_count(m_amplitude_modulator->m_modulator_count, 1);
        uint32_t state = m_amplitude_modulator->m_state.load();

        if (state & NodeState::PROCESSED) {
            current_amplitude += m_amplitude_modulator->get_last_output();
        } else {
            current_amplitude += m_amplitude_modulator->process_sample(0.F);
            atomic_add_flag(m_amplitude_modulator->m_state, NodeState::PROCESSED);
        }
    }

    output *= current_amplitude;
    output += m_offset;

    m_phase += m_phase_inc;
    if (m_phase >= 1.0) {
        m_phase -= std::floor(m_phase);
    }

    m_last_output = output;

    if ((!m_state_saved || (m_state_saved && m_fire_events_during_snapshot))
        && !m_networked_node) {
        notify_tick(output);
    }

    if (m_frequency_modulator) {
        atomic_dec_modulator_count(m_frequency_modulator->m_modulator_count, 1);
        try_reset_processed_state(m_frequency_modulator);
    }
    if (m_amplitude_modulator) {
        atomic_dec_modulator_count(m_amplitude_modulator->m_modulator_count, 1);
        try_reset_processed_state(m_amplitude_modulator);
    }

    return output;
}

std::vector<double> Impulse::process_batch(unsigned int num_samples)
{
    std::vector<double> output(num_samples, 0.0);

    for (unsigned int i = 0; i < num_samples; ++i) {
        output[i] = process_sample(0.0); // Use 0.0 as default input
    }

    return output;
}

void Impulse::reset(float frequency, float amplitude, float offset)
{
    m_phase = 0.0;
    m_amplitude = amplitude;
    m_offset = offset;
    set_frequency(frequency);
    m_last_output = 0.0;
}

HookId Impulse::on_impulse(const TypedHook<GeneratorContext>& callback)
{
    return m_impulse_callbacks.add_unique(adapt_hook(callback), callback.target_type());
}

bool Impulse::remove_hook(const TypedHook<GeneratorContext>& callback)
{
    return m_impulse_callbacks.remove_by_key(callback.target_type());
}

void Impulse::notify_tick(double value)
{
    update_context(value);

    auto& ctx = get_last_context();

    m_callbacks.fire(ctx);
    m_conditional_callbacks.fire(ctx);
    if (m_impulse_occurred) {
        m_impulse_callbacks.fire(ctx);
    }
}

void Impulse::save_state()
{
    m_saved_phase = m_phase;
    m_saved_frequency = m_frequency;
    m_saved_offset = m_offset;
    m_saved_phase_inc = m_phase_inc;
    m_saved_last_output = m_last_output;

    if (m_frequency_modulator)
        m_frequency_modulator->save_state();
    if (m_amplitude_modulator)
        m_amplitude_modulator->save_state();

    m_state_saved = true;
}

void Impulse::restore_state()
{
    m_phase = m_saved_phase;
    m_frequency = m_saved_frequency;
    m_offset = m_saved_offset;
    m_phase_inc = m_saved_phase_inc;
    m_last_output = m_saved_last_output;

    if (m_frequency_modulator)
        m_frequency_modulator->restore_state();
    if (m_amplitude_modulator)
        m_amplitude_modulator->restore_state();

    m_state_saved = false;
}

std::vector<std::pair<ModulatorRole, std::shared_ptr<Node>>>
Impulse::get_modulators() const
{
    std::vector<std::pair<ModulatorRole, std::shared_ptr<Node>>> result;
    if (m_frequency_modulator)
        result.emplace_back(ModulatorRole::FrequencyMod, m_frequency_modulator);
    if (m_amplitude_modulator)
        result.emplace_back(ModulatorRole::AmplitudeMod, m_amplitude_modulator);
    return result;
}

} // namespace MayaFlux::Nodes::Generator
