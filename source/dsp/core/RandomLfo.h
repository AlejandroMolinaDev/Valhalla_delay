#pragma once

#include <cstdint>

#include "dsp/Types.h"
#include "dsp/core/FastMath.h"
#include "dsp/core/Random.h"

namespace oe::dsp
{

/** Smooth random modulation source (wow, flutter, "random" mod).

    The value is a cubic (Catmull-Rom) interpolation of a hashed random
    sequence indexed by the phase, so it can be read at arbitrary phase
    offsets: 0.25 of a step for "quadrature", a large offset for fully
    decorrelated taps, a sign flip for "anti-phase". The sequence repeats every
    2^20 steps, which keeps the double phase exact forever. */
class RandomLfo
{
public:
    explicit RandomLfo (std::uint32_t seedValue = 1u) noexcept : seed (seedValue) {}

    void setSeed (std::uint32_t s) noexcept { seed = s; }
    void setRate (double hz, double sampleRate) noexcept { increment = sampleRate > 0.0 ? hz / sampleRate : 0.0; }
    void reset (double startPhase = 0.0) noexcept { phase = startPhase; }

    void advance() noexcept
    {
        phase += increment;
        if (phase >= kPeriod)
            phase -= kPeriod;
    }

    /** Cubic segment around one step for a given read offset, reused while the
        read point stays inside that step (it changes a few times per second). */
    struct Cache
    {
        double offset = 0.0;
        std::uint32_t n = 0xFFFFFFFFu;
        double a = 0.0, b = 0.0, c = 0.0, d = 0.0;
    };

    /** Value in [-1, 1] at the current phase + offset (offset in steps, >= 0). */
    double value (double offsetSteps, Cache& cache) const noexcept
    {
        auto p = phase + offsetSteps;
        if (p >= kPeriod)
            p -= floorFast (p / kPeriod) * kPeriod;
        const auto n = static_cast<std::uint32_t> (p);
        const auto t = p - static_cast<double> (n);

        if (n != cache.n || ! identical (offsetSteps, cache.offset))
            refresh (cache, n, offsetSteps);

        const auto v = ((cache.a * t + cache.b) * t + cache.c) * t + cache.d;
        return v < -1.0 ? -1.0 : (v > 1.0 ? 1.0 : v);
    }

private:
    static constexpr double kPeriod = 1048576.0; // 2^20 steps
    static constexpr std::uint32_t kMask = (1u << 20) - 1u;

    double sample (std::uint32_t n) const noexcept { return static_cast<double> (hashBipolar (seed, n & kMask)); }

    void refresh (Cache& cache, std::uint32_t n, double offset) const noexcept
    {
        const auto y0 = sample (n - 1u), y1 = sample (n), y2 = sample (n + 1u), y3 = sample (n + 2u);
        cache.n = n;
        cache.offset = offset;
        cache.a = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
        cache.b = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
        cache.c = -0.5 * y0 + 0.5 * y2;
        cache.d = y1;
    }

    std::uint32_t seed;
    double phase = 0.0, increment = 0.0;
};

} // namespace oe::dsp
