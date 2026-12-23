#pragma once

#include <cmath>

#include "dsp/core/Simd.h"

namespace oe::dsp
{

/** Saturation curves used inside the feedback loop (tape has its own
    TapeShaper below). All kernels process left and right in parallel.

    Every curve is bounded (|y| <= ~1.05), which keeps Feedback up to 200 %
    from blowing up: the loop self-oscillates into the curve instead of
    growing without limit. Every curve also has a small-signal slope of exactly
    1, so the Feedback knob means the same thing in every mode (100 % = unity
    loop gain for quiet signals). */
enum class SatCurve
{
    Clean,      // very soft, high threshold (modern digital, Future era)
    Soft,       // tanh-like rational curve
    Converter,  // 80s converter: linear until ~-1 dBFS then a short knee into clip
    Bbd,        // op-amp style: soft but with a firmer ceiling, slight asymmetry
    Thick       // dense, early-compressing curve (Analog+)
};

namespace sat
{
    /** Rational approximation of tanh, exact limit at |x| >= 3. */
    inline Float2 tanhApprox (Float2 x) noexcept
    {
        const auto x2 = x * x;
        const auto y = x * (Float2 (27.0f) + x2) / (Float2 (27.0f) + Float2 (9.0f) * x2);
        return select (abs (x) > Float2 (3.0f), copySign (Float2 (1.0f), x), y);
    }

    /** Linear up to `knee`, then a tanh curve asymptotic to knee + range. */
    inline Float2 kneed (Float2 x, float knee, float range, float slope) noexcept
    {
        const auto a = abs (x);
        const auto over = a > Float2 (knee);
        if (! any (over))
            return x;
        const auto y = Float2 (knee) + Float2 (range) * tanhApprox ((a - Float2 (knee)) * Float2 (slope));
        return select (over, copySign (y, x), x);
    }

    inline Float2 clean (Float2 x) noexcept { return kneed (x, 0.8f, 0.2f, 5.0f); }

    inline Float2 converter (Float2 x) noexcept { return kneed (x, 0.89f, 0.11f, 9.0f); }

    /** Op-amp / chip: soft, slightly asymmetric (x|x| term), unity slope. */
    inline Float2 bbd (Float2 x) noexcept
    {
        return tanhApprox (x + Float2 (0.04f) * x * abs (x));
    }

    /** Earlier, denser compression (lower ceiling) with a touch of even harmonics. */
    inline Float2 thick (Float2 x) noexcept
    {
        const Float2 c (0.75f);
        return c * tanhApprox ((x + Float2 (0.08f) * x * abs (x)) / c);
    }
} // namespace sat

/** Tape curve: a small DC bias before a symmetric curve gives an asymmetric
    transfer (even harmonics); offset and slope are removed so that silence
    stays silent and the small-signal gain is 1. */
class TapeShaper
{
public:
    explicit TapeShaper (float biasAmount = 0.12f) noexcept { setBias (biasAmount); }

    void setBias (float b) noexcept
    {
        bias = b;
        offset = sat::tanhApprox (Float2 (b)).left();
        // Slope of tanhApprox at the bias point.
        const auto x2 = b * b;
        const auto d = 27.0f + 9.0f * x2;
        slope = (27.0f + 3.0f * x2) * (27.0f + 9.0f * x2) / (d * d) - 18.0f * x2 * (27.0f + x2) / (d * d);
    }

    Float2 process (Float2 x) const noexcept
    {
        return (sat::tanhApprox (x + Float2 (bias)) - Float2 (offset)) / Float2 (slope);
    }

    /** Tape driven harder: lower ceiling, earlier compression. */
    Float2 processHot (Float2 x) const noexcept
    {
        const Float2 c (0.8f);
        return c * process (x / c);
    }

private:
    float bias = 0.0f, offset = 0.0f, slope = 1.0f;
};

inline Float2 saturate (SatCurve curve, Float2 x) noexcept
{
    switch (curve)
    {
        case SatCurve::Clean:     return sat::clean (x);
        case SatCurve::Soft:      return sat::tanhApprox (x);
        case SatCurve::Converter: return sat::converter (x);
        case SatCurve::Bbd:       return sat::bbd (x);
        case SatCurve::Thick:     return sat::thick (x);
    }
    return x;
}

inline float dbToGain (float db) noexcept { return std::pow (10.0f, db * 0.05f); }
inline double dbToGain (double db) noexcept { return std::pow (10.0, db * 0.05); }

} // namespace oe::dsp
