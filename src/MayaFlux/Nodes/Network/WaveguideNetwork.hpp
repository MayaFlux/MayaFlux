#pragma once

#include "NodeNetwork.hpp"

#include "MayaFlux/Kinesis/Stochastic/Stochastic.hpp"
#include "MayaFlux/Transitive/Memory/RingBuffer.hpp"

namespace MayaFlux::Nodes::Generator {
class Generator;
}

namespace MayaFlux::Nodes::Filters {
class Filter;
}

namespace MayaFlux::Nodes::Network {

/**
 * @struct WaveguideControls
 * @brief Controls of a WaveguideNetwork, each a number or a mapped source.
 */
struct WaveguideControls {
    Control scale; ///< Output scale
    Control frequency; ///< Fundamental in Hz
    Control damping; ///< Loop loss factor
    Control position; ///< Pickup position along the delay line
    Control exciter_duration; ///< Noise burst duration in seconds
    Control measurement_mode; ///< Above one half the output is velocity, not pressure
};

MF_DESCRIBE(WaveguideControls)

/**
 * @class WaveguideNetwork
 * @brief Digital waveguide synthesis via uni- and bidirectional delay-line architectures
 *
 * CONCEPT:
 * ========
 * Digital waveguide synthesis models vibrating structures as traveling waves
 * propagating through delay lines. A loop filter at each termination simulates
 * frequency-dependent energy loss. This complements ModalNetwork (frequency-domain)
 * with time-domain physical modeling: where ModalNetwork decomposes resonance into
 * independent modes, WaveguideNetwork simulates wave propagation directly.
 *
 * PROPAGATION MODES:
 * ==================
 * WaveguideSegment is direction-agnostic and supports both modes via PropagationMode:
 *
 * UNIDIRECTIONAL (STRING):
 *   Single loop. Wave circulates on p_plus only. Karplus-Strong extended model.
 *   Loop filter at the single termination controls frequency-dependent damping.
 *
 *     exciter ──► p_plus ──► [delay N] ──► loop_filter ──► loss ──┐
 *     output  ◄── tap(pickup_sample)                               │
 *                 └─────────────────────────────────────────────────┘
 *
 * BIDIRECTIONAL (TUBE):
 *   Two rails. p_plus travels toward the open end, p_minus returns toward the
 *   closed end. Reflection sign at each termination determines harmonic series:
 *   - Closed end (mouthpiece): pressure antinode, sign preserved
 *   - Open end (bell): pressure node, sign inverted
 *   Output is the physical pressure sum p_plus[pickup] + p_minus[pickup].
 *
 *     exciter ──► p_plus  ──► [delay N] ──► open filter ──► loss ──► open-end  (−)
 *     output  ◄── tap                                                     │
 *                 p_minus ◄── [delay N] ◄── closed filter ◄── loss ◄── closed-end (+)
 *
 * EXCITATION:
 * ===========
 * pluck() seeds p_plus with a triangle waveform (shaped initial displacement).
 * strike() seeds p_plus with a Gaussian-windowed noise burst at the strike point.
 * Both clear p_minus, ensuring a clean bidirectional state on re-excitation.
 * Continuous and sample-based exciters inject per-sample into p_plus at the
 * closed end on every call to process_batch().
 *
 * USAGE:
 * ======
 * ```cpp
 * // Plucked string
 * auto string = std::make_shared<WaveguideNetwork>(
 *     WaveguideNetwork::WaveguideType::STRING, 220.0);
 * string->pluck(0.3, 0.8);
 *
 * // Cylindrical bore (clarinet-like, odd harmonics)
 * auto tube = std::make_shared<WaveguideNetwork>(
 *     WaveguideNetwork::WaveguideType::TUBE, 220.0);
 * tube->strike(0.1, 0.9);
 *
 * // Via vega API:
 * auto string = vega.WaveguideNetwork(WaveguideType::STRING, 220.0)[0] | Audio;
 * string->pluck(0.3, 0.8);
 * ```
 *
 * PARAMETER MAPPING:
 * ==================
 * - "frequency": Fundamental frequency in Hz (BROADCAST)
 * - "damping" / "loss": Loop filter cutoff / loss factor (BROADCAST)
 * - "position": Pickup position along the delay line (BROADCAST)
 */
class MAYAFLUX_API WaveguideNetwork : public NodeNetwork {
public:
    using Controls = WaveguideControls;

    /**
     * @enum WaveguideType
     * @brief Physical structure being modeled
     */
    enum class WaveguideType : uint8_t {
        STRING, ///< 1D string (Karplus-Strong extended)
        TUBE, ///< Cylindrical bore (future: clarinet, flute)
    };

    /**
     * @enum ExciterType
     * @brief Excitation signal types for waveguide synthesis
     */
    enum class ExciterType : uint8_t {
        IMPULSE, ///< Single-sample Dirac impulse
        NOISE_BURST, ///< Short white noise burst (default for pluck)
        FILTERED_NOISE, ///< Spectrally-shaped noise burst
        SAMPLE, ///< User-provided excitation waveform
        CONTINUOUS ///< External node as continuous exciter (bowing)
    };

    /**
     * @enum MeasurementMode
     * @brief Whether node outputs represent pressure or velocity (for future use)
     * Pressure: output is physical pressure at pickup (p_plus + p_minus)
     * Velocity: output is particle velocity at pickup (p_plus - p_minus)
     */
    enum class MeasurementMode : uint8_t {
        PRESSURE, ///< Output is physical pressure at pickup (p_plus + p_minus)
        VELOCITY ///< Output is particle velocity at pickup (p_plus - p_minus)
    };

    /**
     * @enum Termination
     * @brief Which end of the waveguide a loop filter belongs to
     *
     * A TUBE has two terminations, each with its own filter and state. A STRING
     * has one loop termination, which is addressed as OPEN.
     */
    enum class Termination : uint8_t {
        OPEN, ///< Bell or bridge end (radiation, HF rolloff); the only end of a STRING
        CLOSED, ///< Mouthpiece or nut end (reed or embouchure losses)
    };

    /**
     * @struct WaveguideSegment
     * @brief 1D delay-line segment supporting both uni- and bidirectional propagation
     *
     * UNIDIRECTIONAL (STRING):
     *   Only p_plus is active. Wave circulates in a single loop.
     *   p_minus is allocated but never written or read.
     *   Output tapped at pickup_sample along p_plus.
     *
     * BIDIRECTIONAL (TUBE):
     *   Both rails active. p_plus travels toward the open end (bell),
     *   p_minus travels back toward the mouthpiece.
     *   At the open end:    p_minus[0] = -p_plus[end]
     *   At the closed end:  p_plus[0] = p_minus[end]
     *   Output is p_plus[pickup] + p_minus[pickup] (physical pressure sum).
     *
     * Both rails share the same integer/fractional delay length. Each end of a
     * TUBE has its own loop filter, so the two rails never share filter state.
     * The propagation mode is set once at construction and never changes.
     */
    struct WaveguideSegment {
        /**
         * @enum PropagationMode
         * @brief Whether this segment uses one or two traveling-wave rails
         */
        enum class PropagationMode : uint8_t {
            UNIDIRECTIONAL, ///< Single loop (STRING)
            BIDIRECTIONAL, ///< Forward + backward rails (TUBE)
        };

        Memory::HistoryBuffer<double> p_plus; ///< Forward-traveling wave rail
        Memory::HistoryBuffer<double> p_minus; ///< Backward-traveling wave rail (BIDIRECTIONAL only)
        std::shared_ptr<Filters::Filter> loop_filter; ///< UNIDIRECTIONAL: single termination filter, unused by BIDIRECTIONAL
        std::shared_ptr<Filters::Filter> loop_filter_closed; ///< BIDIRECTIONAL: closed-end filter (mouthpiece/nut), applied to p_minus
        std::shared_ptr<Filters::Filter> loop_filter_open; ///< BIDIRECTIONAL: open-end filter (bell/bridge), applied to p_plus
        PropagationMode mode { PropagationMode::UNIDIRECTIONAL };
        double loss_factor { 0.996 };
        double reflection_closed { 1.0 }; ///< Closed-end reflection; a lumped string loop keeps +1 because its two inversions cancel
        double reflection_open { 1.0 }; ///< Open-end reflection; a tube configures this to -1

        /**
         * @brief Construct segment with both rails at the specified length
         * @param length  Delay-line length in samples
         * @param prop_mode  Propagation mode; determines which rails are active
         *
         * Both rails are always allocated regardless of mode to avoid
         * conditional sizing logic at call sites. The UNIDIRECTIONAL path
         * simply never touches p_minus.
         */
        explicit WaveguideSegment(size_t length,
            PropagationMode prop_mode = PropagationMode::UNIDIRECTIONAL)
            : p_plus(length)
            , p_minus(length)
            , mode(prop_mode)
        {
        }
    };

    //-------------------------------------------------------------------------
    // Construction
    //-------------------------------------------------------------------------

    /**
     * @brief Create waveguide network with specified type and frequency
     * @param type Physical structure to model
     * @param fundamental_freq Sounding fundamental in Hz. A TUBE is a closed-open
     *        bore, so each rail is a quarter of the period long
     * @param sample_rate Sample rate in Hz, the registered one unless given
     */
    WaveguideNetwork(
        WaveguideType type,
        double fundamental_freq,
        double sample_rate = Nodes::s_registered_sample_rate);

    //-------------------------------------------------------------------------
    // NodeNetwork Interface
    //-------------------------------------------------------------------------

    void process_batch(unsigned int num_samples) override;

    [[nodiscard]] size_t get_node_count() const override { return m_segments.size(); }

    void initialize() override;
    void reset() override;

    [[nodiscard]] std::optional<double> get_node_output(size_t index) const override;
    [[nodiscard]] std::unordered_map<std::string, std::string> get_metadata() const override;
    [[nodiscard]] std::optional<std::span<const double>> get_node_audio_buffer(size_t index) const override;

    //-------------------------------------------------------------------------
    // Parameter Mapping
    //-------------------------------------------------------------------------

    void map_parameter(const std::string& param_name,
        const std::shared_ptr<Node>& source,
        MappingMode mode = MappingMode::BROADCAST) override;

    void map_parameter(const std::string& param_name,
        const std::shared_ptr<NodeNetwork>& source) override;

    void unmap_parameter(const std::string& param_name) override;

    //-------------------------------------------------------------------------
    // Excitation
    //-------------------------------------------------------------------------

    /**
     * @brief Pluck the string at a normalized position
     * @param position Normalized position along string (0.0 to 1.0)
     * @param strength Excitation amplitude (0.0 to 1.0+)
     *
     * Seeds the delay line with a triangle. A string seed has its average
     * removed, because the lumped loop would otherwise hold it as a DC offset.
     * Position affects spectral content: 0.5 = center (warm), near 0/1 = bridge (bright).
     */
    void pluck(double position = 0.5, double strength = 1.0);

    /**
     * @brief Strike the string/tube with an impulse
     * @param position Normalized strike position
     * @param strength Excitation amplitude
     */
    void strike(double position = 0.5, double strength = 1.0);

    /**
     * @brief Set exciter type
     */
    void set_exciter_type(ExciterType type);

    void release();

    /**
     * @brief Get current exciter type
     */
    [[nodiscard]] ExciterType get_exciter_type() const { return m_exciter_type; }

    /**
     * @brief Set noise burst duration for exciter
     * @param seconds Duration in seconds
     */
    [[deprecated("use set({ .exciter_duration = ... })")]] void set_exciter_duration(double seconds);

    /**
     * @brief Set filter for shaped noise excitation
     * @param filter Filter node for spectral shaping (FILTERED_NOISE only)
     */
    void set_exciter_filter(const std::shared_ptr<Filters::Filter>& filter) { m_exciter_filter = filter; }

    /**
     * @brief Set custom excitation waveform
     * @param sample Excitation waveform (SAMPLE only)
     */
    void set_exciter_sample(const std::vector<double>& sample);

    /**
     * @brief Set continuous exciter node (for bowing/blowing)
     * @param node Source node providing continuous excitation
     *
     * If the exciter type is already CONTINUOUS the drive starts immediately,
     * so the order of set_exciter_type and set_exciter_node does not matter.
     */
    void set_exciter_node(const std::shared_ptr<Node>& node)
    {
        m_exciter_node = node;
        if (node && m_exciter_type == ExciterType::CONTINUOUS) {
            initialize_exciter();
        }
    }

    //-------------------------------------------------------------------------
    // Waveguide Control
    //-------------------------------------------------------------------------

    /**
     * @brief Set fundamental frequency
     * @param freq Frequency in Hz
     *
     * Recomputes delay line length. Fractional part handled via interpolation.
     * The delay allows for the read order and for the default loop filters, so a
     * ring with the default filters repeats at this frequency. A replacement
     * filter with its own group delay shifts the pitch by that delay on every pass.
     */
    [[deprecated("use set({ .frequency = ... })")]] void set_fundamental(double freq);

    /**
     * @brief Get current fundamental frequency
     */
    [[nodiscard, deprecated("use get().frequency")]] double get_fundamental() const { return m_fundamental; }

    /** @brief Fills the controls whose value the network holds outside the struct. */
    void read_controls(WaveguideControls& controls) const;

    /**
     * @brief Set per-sample energy loss factor
     * @param loss Factor applied per sample (0.99-1.0 typical)
     *
     * Controls overall decay time. Values closer to 1.0 sustain longer.
     */
    [[deprecated("use set({ .damping = ... })")]] void set_loss_factor(double loss);

    /**
     * @brief Get current loss factor
     */
    [[nodiscard, deprecated("use get().damping")]] double get_loss_factor() const;

    /**
     * @brief Replace the loop filter at one termination
     * @param filter IIR or FIR filter applied in the feedback loop, or null for none
     * @param end Termination the filter belongs to
     *
     * Every termination starts with its own averaging filter, y[n] = 0.5*(x[n] + x[n-1]),
     * which simulates frequency-dependent damping.
     *
     * A STRING has one termination: the filter is always installed as its loop filter, and
     * Termination::CLOSED logs a warning. A TUBE has two: only the named end changes and
     * the other keeps its filter, so set_loop_filters replaces both in one call.
     *
     * A filter holds state, so one object cannot serve both ends of a TUBE. A filter
     * already installed at the other end is refused and an error is logged.
     */
    void set_loop_filter(const std::shared_ptr<Filters::Filter>& filter,
        Termination end = Termination::OPEN);

    /**
     * @brief Replace the loop filter at both terminations of a TUBE
     * @param open Filter for the open end, or null for none
     * @param closed Filter for the closed end, or null for none
     *
     * The two must be distinct objects, since each keeps its own state. Passing the
     * same object logs an error and changes neither end. A STRING has no closed end:
     * `open` becomes its loop filter and a warning is logged.
     */
    void set_loop_filters(const std::shared_ptr<Filters::Filter>& open,
        const std::shared_ptr<Filters::Filter>& closed);

    /**
     * @brief Set pickup position along the string
     * @param position Normalized position (0.0 to 1.0)
     *
     * Determines where the output is read from the delay line.
     * Different positions emphasize different harmonics.
     */
    [[deprecated("use set({ .position = ... })")]] void set_pickup_position(double position);

    /**
     * @brief Get current pickup position
     */
    [[nodiscard, deprecated("use get().position")]] double get_pickup_position() const;

    /**
     * @brief Get waveguide type
     */
    [[nodiscard]] WaveguideType get_type() const { return m_type; }

    /**
     * @brief Get read-only access to segments
     */
    [[nodiscard]] const std::vector<WaveguideSegment>& get_segments() const { return m_segments; }

    /**
     * @brief Set measurement mode for output
     * @param mode Whether outputs represent pressure or velocity
     */
    [[deprecated("use set({ .measurement_mode = ... })")]] void set_measurement_mode(MeasurementMode mode)
    {
        m_controls.measurement_mode.settle();
        m_measurement_mode = mode;
    }

    /**
     * @brief Get current measurement mode
     */
    [[nodiscard, deprecated("use get().measurement_mode")]] MeasurementMode get_measurement_mode() const { return m_measurement_mode; }

private:
    //-------------------------------------------------------------------------
    // Internal State
    //-------------------------------------------------------------------------

    WaveguideControls& m_controls;
    WaveguideType m_type;
    double m_fundamental;

    std::vector<WaveguideSegment> m_segments;

    size_t m_delay_length_integer { 0 };
    double m_delay_length_fraction { 0.0 };
    size_t m_pickup_sample { 0 };
    double m_pickup_position { 0.5 };

    //-------------------------------------------------------------------------
    // Exciter State
    //-------------------------------------------------------------------------

    ExciterType m_exciter_type { ExciterType::NOISE_BURST };
    MeasurementMode m_measurement_mode { MeasurementMode::PRESSURE };
    double m_exciter_duration { 0.005 };
    std::vector<double> m_exciter_sample;
    std::shared_ptr<Filters::Filter> m_exciter_filter;
    std::shared_ptr<Node> m_exciter_node;

    size_t m_exciter_sample_position {};
    bool m_exciter_active {};
    size_t m_exciter_samples_remaining {};

    double m_exciter_strength { 1.0 };
    std::vector<double> m_exciter_node_buffer;
    size_t m_exciter_node_buffer_pos {};

    //-------------------------------------------------------------------------
    // Output
    //-------------------------------------------------------------------------

    mutable double m_last_output {};

    Kinesis::Stochastic::Stochastic m_random_generator;

    //-------------------------------------------------------------------------
    // Internal Methods
    //-------------------------------------------------------------------------

    void compute_delay_length();
    void create_default_loop_filter();

    /**
     * @brief Read from delay line with linear fractional interpolation
     * @param delay History buffer to read from
     * @param integer_part Integer delay in samples
     * @param fraction Fractional delay (0.0 to 1.0)
     * @return Interpolated sample value
     */
    [[nodiscard]] double read_with_interpolation(
        const Memory::HistoryBuffer<double>& delay,
        size_t integer_part,
        double fraction) const;

    double generate_exciter_sample();
    void initialize_exciter();

    void update_mapped_parameters();
    void apply_broadcast_parameter(ParameterKey param, double value);
    void apply_one_to_one_parameter(ParameterKey param, const std::shared_ptr<NodeNetwork>& source);

    void apply_controls();
    void apply_fundamental(double freq);
    void apply_loss_factor(double loss);
    void apply_pickup_position(double position);
    [[nodiscard]] double loss_factor() const;
    [[nodiscard]] double pickup_position() const;

    void process_unidirectional(WaveguideSegment& seg, unsigned int num_samples, std::vector<double>& out);
    void process_bidirectional(WaveguideSegment& seg, unsigned int num_samples, std::vector<double>& out);
    double observe_sample(const WaveguideSegment& seg) const;
};

} // namespace MayaFlux::Nodes::Network
#include "WaveguideNetwork.describe.hpp"
