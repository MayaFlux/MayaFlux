#ifndef NN_FOURIER_GLSL
#define NN_FOURIER_GLSL

vec2 times(vec2 a, vec2 b)
{
    return vec2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

/**
 * @brief The point k of n around the circle, counted against the clock for a sign of 1.
 *
 * k is below n and n at most 2^28. The angle is brought within an eighth of a turn
 * in whole numbers, so the result is as close as a float holds on every device.
 */
vec2 turn(uint k, uint n, float sign_of)
{
    const uint eighth = 8u * k / n;
    const uint rest = 8u * k - eighth * n;
    const bool odd = (eighth & 1u) != 0u;
    const float t = 0.78539816339744831 * (float(odd ? n - rest : rest) / float(n));
    const float z = t * t;
    const float s = t + t * z * ((-1.9515295891e-4 * z + 8.3321608736e-3) * z - 1.6666654611e-1);
    const float c = (1.0 - 0.5 * z) + z * z * ((2.443315711809948e-5 * z - 1.388731625493765e-3) * z + 4.166664568298827e-2);
    vec2 at = ((eighth + 1u) & 2u) == 0u ? vec2(c, s) : vec2(s, c);
    at.x = eighth >= 2u && eighth < 6u ? -at.x : at.x;
    at.y = eighth >= 4u ? -at.y : at.y;
    return vec2(at.x, sign_of * at.y);
}

/** @brief The factor a transform of any length n is turned into a convolution with. k is below n and n below 65536. */
vec2 chirp(uint k, uint n, float sign_of)
{
    return turn((k * k) % (2u * n), 2u * n, sign_of);
}

#endif
