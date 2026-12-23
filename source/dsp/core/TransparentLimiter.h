#pragma once

#include <algorithm>
#include <cmath>

#include "dsp/Types.h"
#include "dsp/core/Simd.h"

namespace oe::dsp
{

/** Stereo-linked, program-dependent limiter without look-ahead (zero latency).

    Used in the loop of the Clean (program dependent, faster release on
    transients, slower on sustained material) and Crystal (very gentle,
    nearly colourless) modes. Gain changes are smoothed so it does not
    distort the way a clipper would. */
class TransparentLimiter
{
public:
    struct Settings
    {
        float thresholdDb = -3.0f;
        float attackMs = 1.0f;
        float releaseFastMs = 40.0f;
        float releaseSlowMs = 600.0f;
        float ceiling = 1.0f; // hard safety ceiling after the gain stage
    };

    void prepare (double sampleRate, const Settings& s) noexcept
    {
        threshold = std::pow (10.0, static_cast<double> (s.thresholdDb) / 20.0);
        ceiling = static_cast<double> (s.ceiling);
        auto coeff = [sampleRate] (float ms) { return 1.0 - std::exp (-1.0 / (static_cast<double> (ms) * 0.001 * sampleRate)); };
        attackCoeff = coeff (s.attackMs);
        releaseFast = coeff (s.releaseFastMs);
        releaseSlow = coeff (s.releaseSlowMs);
        rmsCoeff = coeff (300.0f);
        reset();
    }

    void reset() noexcept
    {
        gain = 1.0;
        rms = 0.0;
    }

    Float2 process (Float2 x) noexcept
    {
        const auto d = toDouble (x);
        const auto dl = d.left(), dr = d.right();
        const auto peak = std::max (std::abs (dl), std::abs (dr));
        rms += rmsCoeff * (0.5 * (dl * dl + dr * dr) - rms);

        const auto target = peak > threshold ? threshold / peak : 1.0;
        if (target < gain)
        {
            gain += attackCoeff * (target - gain);
        }
        else if (! identical (gain, target)) // at rest (gain 1, below threshold) there is nothing to release
        {
            // Program dependence: high crest factor (transient material) -> fast release,
            // dense sustained material -> slow release (less pumping, less distortion).
            const auto crest = peak / std::sqrt (rms + 1.0e-12);
            const auto mixAmt = std::clamp ((crest - 1.5) / 4.0, 0.0, 1.0);
            const auto rel = releaseSlow + mixAmt * (releaseFast - releaseSlow);
            gain += rel * (target - gain);
        }

        return toFloat (clamp (d * Double2 (gain), Double2 (-ceiling), Double2 (ceiling)));
    }

private:
    double threshold = 0.7, ceiling = 1.0;
    double attackCoeff = 0.0, releaseFast = 0.0, releaseSlow = 0.0, rmsCoeff = 0.0;
    double gain = 1.0, rms = 0.0;
};

/** Final safety limiter on the wet signal: instant attack, smooth release,
    then a hard clip at -0.3 dBFS that guarantees the output stays bounded. */
class SafetyLimiter
{
public:
    static constexpr float kCeiling = 0.96605f; // -0.3 dBFS

    void prepare (double sampleRate) noexcept
    {
        release = 1.0 - std::exp (-1.0 / (0.08 * sampleRate));
        gain = 1.0;
    }

    void reset() noexcept { gain = 1.0; }

    Float2 process (Float2 x) noexcept
    {
        constexpr double threshold = 0.93;
        const auto peak = static_cast<double> (std::max (std::abs (x.left()), std::abs (x.right())));
        const auto target = peak > threshold ? threshold / peak : 1.0;
        gain = target < gain ? target : gain + release * (target - gain);
        const auto y = toFloat (toDouble (x) * Double2 (gain));
        return { std::clamp (y.left(), -kCeiling, kCeiling), std::clamp (y.right(), -kCeiling, kCeiling) };
    }

private:
    double release = 0.0, gain = 1.0;
};

} // namespace oe::dsp
