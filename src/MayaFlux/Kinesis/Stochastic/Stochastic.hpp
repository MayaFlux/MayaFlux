#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

namespace MayaFlux::Kinesis::Stochastic {

/**
 * @enum Algorithm
 * @brief What a Stochastic draws.
 */
enum class Algorithm : uint8_t {
    UNIFORM, ///< Flat over the range
    NORMAL, ///< Gaussian around the middle of the range, truncated to it
    EXPONENTIAL, ///< Exponential decay from the bottom of the range, truncated to it
    POISSON, ///< Whole counts above the bottom of the range, truncated to it
    PERLIN, ///< Fractal gradient noise, moved along by settings.rate each draw
    GENDY, ///< Xenakis' dynamic stochastic synthesis: breakpoints that random walk in amplitude and duration as the wave passes them
    BROWNIAN, ///< A random walk reflected at the ends of the range
    PINK, ///< 1/f noise, equal energy per octave, by the Voss-McCartney sum
    BLUE ///< Noise rising 3 dB per octave, the difference of pink
};

/**
 * @struct StochasticSettings
 * @brief Settings of a Stochastic; each field is read by the algorithms it names.
 */
struct StochasticSettings {
    /** NORMAL: the range over the standard deviation. EXPONENTIAL: the range over the mean. */
    double spread { 4.0 };
    /** POISSON: mean count above the bottom of the range; 0 takes half the range. */
    double mean { 0.0 };
    /** BROWNIAN: largest step of a draw, as a fraction of the range. */
    double step { 0.01 };
    /** PERLIN: octaves summed. */
    uint32_t octaves { 4 };
    /** PERLIN: amplitude of each octave over the one before. */
    double persistence { 0.5 };
    /** PERLIN: frequency of each octave over the one before. */
    double lacunarity { 2.0 };
    /** PERLIN: distance moved along the noise by each draw. */
    double rate { 0.01 };
    /** PINK and BLUE: rows of the Voss-McCartney sum, an octave each, from 1 to 32. */
    uint32_t rows { 16 };
    /** GENDY: breakpoints in a cycle, at least 2. */
    uint32_t breakpoints { 12 };
    /** GENDY: largest step of a breakpoint's amplitude walk, within -1 to 1. */
    double amplitude_step { 0.05 };
    /** GENDY: largest step of a breakpoint's duration walk, as a fraction of shortest to longest. */
    double duration_step { 0.05 };
    /** GENDY: fewest draws a breakpoint lasts, at least 1. */
    uint32_t shortest { 4 };
    /** GENDY: most draws a breakpoint lasts, at least shortest. */
    uint32_t longest { 64 };
};

MF_DESCRIBE(StochasticSettings)

/**
 * @class Stochastic
 * @brief Draws from distributions and stochastic processes, the same numbers for any domain.
 *
 * Values come from four interleaved xoshiro256++ streams stepped together, on
 * AVX2 or NEON where the build has them, so filling a span is a few
 * instructions a value. A seed repeats every draw exactly, and fill() and
 * batch() give exactly what as many calls of operator() would: what a
 * rejection step takes more of comes from a second stream, so the main one is
 * used the same way by one draw at a time or by four. Without a seed, a new
 * instance takes one from the system's entropy.
 *
 * Memoryless: UNIFORM, NORMAL and EXPONENTIAL (both by Marsaglia and Tsang's
 * ziggurat), POISSON (Knuth's product below a mean of 30, Hormann's PTRS
 * above). Truncated draws are drawn again rather than clamped, so the shape
 * holds up to the range's ends. Processes, which change with each draw:
 * BROWNIAN, PINK, BLUE, GENDY and PERLIN; reset_state() starts them again.
 *
 * It is a plain value: copying one copies its streams and processes, so a
 * copy continues exactly as the original would. One instance belongs to one
 * thread at a time.
 *
 * @code
 * Stochastic walker(Algorithm::BROWNIAN, 7);
 * walker.set_settings({ .step = 0.02 });
 * std::vector<double> block(512);
 * walker.fill(block, -1.0, 1.0);
 * @endcode
 */
class MAYAFLUX_API Stochastic {
public:
    /** @brief A generator seeded from the system's entropy. */
    explicit Stochastic(Algorithm algorithm = Algorithm::UNIFORM);

    /** @brief A generator whose draws a seed fixes. */
    Stochastic(Algorithm algorithm, uint64_t seed);

    /** @brief Seed the streams and start the processes again. */
    void seed(uint64_t seed);

    /** @brief Change what is drawn; the processes start again when it changes. */
    void set_algorithm(Algorithm algorithm);

    [[nodiscard]] Algorithm get_algorithm() const noexcept { return m_algorithm; }

    [[nodiscard]] const StochasticSettings& settings() const noexcept { return m_settings; }

    /** @brief Change the settings; the processes start again when their shape changes. */
    void set_settings(const StochasticSettings& settings);

    /**
     * @brief One draw within [min, max].
     * @throws std::invalid_argument When min is above max.
     */
    [[nodiscard]] double operator()(double min, double max);

    /**
     * @brief Fill a span with draws within [min, max], exactly as that many calls of operator() would.
     * @throws std::invalid_argument When min is above max.
     */
    void fill(std::span<double> out, double min, double max);

    /** @brief count draws within [min, max], as fill gives them. */
    [[nodiscard]] std::vector<double> batch(double min, double max, size_t count);

    /**
     * @brief The PERLIN field at a point, whatever the algorithm, from -1 to 1.
     *
     * Fractal gradient noise of settings.octaves octaves, fixed by the seed and
     * changing nothing, so any point can be asked for in any order.
     */
    [[nodiscard]] double at(double x, double y = 0.0, double z = 0.0) const;

    /** @brief A value in [0, 1) from the main stream, as UNIFORM draws it. */
    [[nodiscard]] double unit();

    /** @brief A whole number in [0, count), 0 for a count of 0. */
    [[nodiscard]] size_t index(size_t count);

    /** @brief Put values in an order drawn uniformly among all orders (Fisher and Yates). */
    template <typename T>
    void shuffle(std::span<T> values)
    {
        for (size_t i = values.size(); i > 1; --i) {
            std::swap(values[i - 1], values[index(i)]);
        }
    }

    /** @brief Start the processes again from their beginnings; the streams go on. */
    void reset_state();

private:
    struct Lanes {
        std::array<uint64_t, 16> words {};
    };

    struct Process {
        double value { 0.0 };
        bool started { false };
        double phase { 0.0 };
        uint64_t count { 0 };
        std::array<double, 32> rows {};
        double rows_sum { 0.0 };
        double white { 0.0 };
        double previous { 0.0 };
        std::vector<double> amplitudes;
        std::vector<double> durations;
        size_t segment { 0 };
        double elapsed { 0.0 };
    };

    void refill();
    [[nodiscard]] double slow_unit();
    [[nodiscard]] double draw_normal();
    [[nodiscard]] double draw_exponential();
    [[nodiscard]] double slow_normal();
    [[nodiscard]] double slow_exponential();
    [[nodiscard]] double normal_rest(double u, size_t layer, double x);
    [[nodiscard]] double exponential_rest(size_t layer, double x);
    [[nodiscard]] double draw_poisson(double mean);
    [[nodiscard]] double draw_process(double min, double max);
    [[nodiscard]] double pink(double min, double max);
    [[nodiscard]] double gendy(double min, double max);
    void fill_units(std::span<double> out, double min, double max);
    void fill_ziggurat(std::span<double> out, double min, double max, bool normal);

    Algorithm m_algorithm;
    StochasticSettings m_settings;
    uint64_t m_seed { 0 };
    Lanes m_lanes;
    std::array<double, 4> m_ready {};
    uint32_t m_ready_count { 0 };
    std::array<uint64_t, 4> m_slow {};
    Process m_process;
};

/** @brief A uniform generator seeded from the system's entropy. */
inline Stochastic uniform() { return Stochastic(Algorithm::UNIFORM); }

/** @brief A Gaussian generator; spread is the range over the standard deviation. */
inline Stochastic gaussian(double spread = 4.0)
{
    Stochastic gen(Algorithm::NORMAL);
    gen.set_settings({ .spread = spread });
    return gen;
}

/** @brief A fractal gradient noise generator. */
inline Stochastic perlin(uint32_t octaves = 4, double persistence = 0.5)
{
    Stochastic gen(Algorithm::PERLIN);
    gen.set_settings({ .octaves = octaves, .persistence = persistence });
    return gen;
}

/** @brief A dynamic stochastic synthesis generator. */
inline Stochastic gendy(uint32_t breakpoints = 12)
{
    Stochastic gen(Algorithm::GENDY);
    gen.set_settings({ .breakpoints = breakpoints });
    return gen;
}

/** @brief A random walk; step is the largest step as a fraction of the range. */
inline Stochastic brownian(double step = 0.01)
{
    Stochastic gen(Algorithm::BROWNIAN);
    gen.set_settings({ .step = step });
    return gen;
}

}

#include "Stochastic.describe.hpp"
