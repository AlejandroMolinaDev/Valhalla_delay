#pragma once

#include <cstdint>
#include <cstring>

#include "dsp/core/Simd.h"

namespace oe::dsp
{

// Inline replacements for libm calls that used to run once or more per sample.
//
// These are not "fast approximations": the polynomials are carried far enough
// that the truncation error is below the rounding error of double precision
// (absolute error < 1e-15, i.e. below -300 dBFS), verified against libm in
// tests/dsp/FastMathTests.cpp. They are faster because they are inlined, have
// no argument reduction for huge inputs, and work on two lanes at once.

/** floor() for |x| < 2^62. Exact. */
inline double floorFast (double x) noexcept
{
    const auto t = static_cast<double> (static_cast<std::int64_t> (x));
    return t > x ? t - 1.0 : t;
}

/** std::round (half away from zero) for |x| < 2^23. Exact. */
inline float roundFast (float x) noexcept
{
    const auto t = static_cast<float> (static_cast<std::int32_t> (x));
    const auto d = x - t; // exact
    return d >= 0.5f ? t + 1.0f : (d <= -0.5f ? t - 1.0f : t);
}

/** Brings a phase that moved by less than one cycle back into [0, 1]:
    same result as p - floor (p). */
inline double wrapPhase (double p) noexcept
{
    return p >= 1.0 ? p - 1.0 : (p < 0.0 ? p + 1.0 : p);
}

namespace detail
{
    /** sin (x) for |x| <= pi/2 (Taylor to x^21: truncation < 1.3e-18). */
    template <typename T>
    inline T sinHalfPi (T x) noexcept
    {
        const auto z = x * x;
        const auto z2 = z * z;
        const auto z4 = z2 * z2;
        // Estrin scheme: shorter dependency chains than Horner.
        const auto c0 = T (-1.0 / 6.0) + z * T (1.0 / 120.0);
        const auto c1 = T (-1.0 / 5040.0) + z * T (1.0 / 362880.0);
        const auto c2 = T (-1.0 / 39916800.0) + z * T (1.0 / 6227020800.0);
        const auto c3 = T (-1.0 / 1307674368000.0) + z * T (1.0 / 355687428096000.0);
        const auto c4 = T (-1.0 / 121645100408832000.0) + z * T (1.0 / 51090942171709440000.0);
        const auto high = (c2 + z2 * c3) + z4 * c4;
        const auto poly = (c0 + z2 * c1) + z4 * high;
        return x + x * z * poly;
    }
} // namespace detail

/** sin (2 pi p) for p in [0, 1]. */
template <typename T>
inline T sinTurns (T p) noexcept
{
    // Fold onto [-1/4, 1/4] turns, where the subtractions are exact.
    const auto q = select (p < T (0.25), p, select (p < T (0.75), T (0.5) - p, p - T (1.0)));
    return detail::sinHalfPi (q * T (6.283185307179586476925));
}

/** Phase + a quarter turn, for p in [0, 1]; use with sinTurns to get a cosine. */
template <typename T>
inline T quarterTurnAhead (T p) noexcept
{
    const auto q = p + T (0.25);
    return select (q < T (1.0), q, q - T (1.0));
}

/** exp (x) for |x| < 700, one channel. */
inline double expFast (double x) noexcept
{
    const auto n = floorFast (x * 1.4426950408889634074 + 0.5);
    const auto r = (x - n * 0.693147180369123816490) - n * 1.90821492927058770002e-10; // |r| <= ln2 / 2
    const auto r2 = r * r;
    const auto r4 = r2 * r2;
    const auto c0 = 1.0 / 2.0 + r * (1.0 / 6.0);
    const auto c1 = 1.0 / 24.0 + r * (1.0 / 120.0);
    const auto c2 = 1.0 / 720.0 + r * (1.0 / 5040.0);
    const auto c3 = 1.0 / 40320.0 + r * (1.0 / 362880.0);
    const auto c4 = 1.0 / 3628800.0 + r * (1.0 / 39916800.0);
    const auto c5 = 1.0 / 479001600.0 + r * (1.0 / 6227020800.0);
    const auto poly = (c0 + r2 * c1) + r4 * ((c2 + r2 * c3) + r4 * (c4 + r2 * c5));
    const auto m = 1.0 + (r + r2 * poly);
    const auto bits = static_cast<std::uint64_t> (static_cast<std::int64_t> (n) + 1023) << 52;
    double scale;
    std::memcpy (&scale, &bits, sizeof (scale));
    return m * scale;
}

} // namespace oe::dsp
