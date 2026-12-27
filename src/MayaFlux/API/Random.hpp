#pragma once

namespace MayaFlux {

namespace Kinesis::Stochastic {
    class Stochastic;
}

//-------------------------------------------------------------------------
// Random Number Generation
//-------------------------------------------------------------------------

/**
 * @brief Generates a uniform random number
 * @param start Lower bound (inclusive)
 * @param end Upper bound (exclusive)
 * @return Random number with uniform distribution
 *
 * Draws from a generator the calling thread owns, so concurrent callers never
 * share state and no other helper changes the distribution. Entropy seeded;
 * get_random_engine() does not seed it.
 */
MAYAFLUX_API double get_uniform_random(double start = 0, double end = 1);

/**
 * @brief Generates a gaussian (normal) random number
 * @param start Lower bound for scaling
 * @param end Upper bound for scaling
 * @return Random number with gaussian distribution
 *
 * Draws from a generator the calling thread owns, as get_uniform_random does.
 */
MAYAFLUX_API double get_gaussian_random(double start = 0, double end = 1);

/**
 * @brief Generates an exponential random number
 * @param start Lower bound for scaling
 * @param end Upper bound for scaling
 * @return Random number with exponential distribution
 *
 * Draws from a generator the calling thread owns, as get_uniform_random does.
 */
MAYAFLUX_API double get_exponential_random(double start = 0, double end = 1);

/**
 * @brief Generates a poisson random number
 * @param start Lower bound for scaling
 * @param end Upper bound for scaling
 * @return Random number with poisson distribution
 *
 * Draws from a generator the calling thread owns, as get_uniform_random does.
 */
MAYAFLUX_API double get_poisson_random(double start = 0, double end = 1);

/**
 * @brief Get reference to the default random engine
 * @return Reference to the Stochastic engine instance
 *
 * Provides access to the default random engine for advanced usage and configuration.
 * The get_*_random helpers do not draw from it, so its seed and algorithm are its own.
 */
MAYAFLUX_API Kinesis::Stochastic::Stochastic& get_random_engine();

/**
 * @brief Generates a Brownian motion value
 * @param start Starting value for Brownian motion
 * @param end Upper bound for scaling
 * @return Next value in the Brownian motion sequence
 *
 * Draws from a Brownian generator the calling thread owns. Successive calls on a thread
 * continue one random walk, whatever other helpers are called between them, reflected at
 * start and end: the walk begins halfway between them and takes steps of up to 1% of the range.
 */
MAYAFLUX_API double get_brownian_motion(double start, double end);

}
