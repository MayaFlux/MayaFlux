#include "Random.hpp"

#include "Core.hpp"
#include "MayaFlux/Core/Engine.hpp"
#include "MayaFlux/Kinesis/Stochastic/Stochastic.hpp"

namespace MayaFlux {

namespace {

    template <Kinesis::Stochastic::Algorithm A>
    double draw(double start, double end)
    {
        thread_local Kinesis::Stochastic::Stochastic generator(A);
        return generator(start, end);
    }

}

Kinesis::Stochastic::Stochastic& get_random_engine()
{
    return *get_context().get_stochastic_engine();
}

double get_uniform_random(double start, double end)
{
    return draw<Kinesis::Stochastic::Algorithm::UNIFORM>(start, end);
}

double get_gaussian_random(double start, double end)
{
    return draw<Kinesis::Stochastic::Algorithm::NORMAL>(start, end);
}

double get_exponential_random(double start, double end)
{
    return draw<Kinesis::Stochastic::Algorithm::EXPONENTIAL>(start, end);
}

double get_poisson_random(double start, double end)
{
    return draw<Kinesis::Stochastic::Algorithm::POISSON>(start, end);
}

double get_brownian_motion(double start, double end)
{
    return draw<Kinesis::Stochastic::Algorithm::BROWNIAN>(start, end);
}

}
