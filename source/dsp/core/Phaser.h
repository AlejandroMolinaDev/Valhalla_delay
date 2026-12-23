#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "dsp/core/Lfo.h"
#include "dsp/core/Simd.h"

namespace oe::dsp
{

/** Analog-style phase shifter: 4, 6 or 12 first-order all-pass stages whose
    break frequency is swept exponentially by an LFO, mixed 50/50 with the
    input (notches), with a resonance feedback around the all-pass chain.

    The sweep depth shrinks as the rate rises (depth_eff = depth / (1 + rate /
    1.5 Hz)), as in classic pedals whose LFO amplitude falls with speed. The
    two channels run in quadrature (90°) for a wide stereo sweep. */
class Phaser
{
public:
    static constexpr int kMaxStages = 12;

    void prepare (double sampleRate) noexcept
    {
        fs = sampleRate;
        centre = std::sqrt (kMinHz * kMaxHz);
        halfSpan = std::log (kMaxHz / kMinHz) * 0.5;
        reset();
    }

    void reset() noexcept
    {
        state.fill (Double2 (0.0));
        lastOut = Double2 (0.0);
        lfo.reset();
    }

    /** stages: 4, 6 or 12. rateHz 0.01..10, depth01 and resonance01 0..1. */
    void set (int stages, double rateHz, double depth01, double resonance01) noexcept
    {
        numStages = std::clamp (stages, 2, kMaxStages);
        lfo.setRate (rateHz, fs);
        const auto depth = std::clamp (depth01, 0.0, 1.0) / (1.0 + rateHz / 1.5);
        sweep = halfSpan * depth;
        feedback = 0.85 * std::clamp (resonance01, 0.0, 1.0);
    }

    Float2 process (Float2 input) noexcept
    {
        lfo.advance();
        const Double2 p (lfo.getPhase());
        const auto a = coefficients (sinTurns (Double2 (p.left(), quarterTurnAhead (p.right()))));

        const auto x = toDouble (input);
        auto y = x + Double2 (feedback) * lastOut;
        for (int i = 0; i < numStages; ++i)
        {
            // Transposed direct form II first-order all-pass: y = a*x + s; s = x - a*y.
            auto& z = state[static_cast<std::size_t> (i)];
            const auto out = a * y + z;
            z = y - a * out;
            y = out;
        }
        lastOut = y;
        return toFloat (Double2 (0.5) * (x + y));
    }

private:
    static constexpr double kMinHz = 180.0;
    static constexpr double kMaxHz = 5200.0;

    /** First-order all-pass coefficients (t - 1) / (t + 1), t = tan (pi hz / fs),
        written with sine and cosine so that a single division is needed. */
    Double2 coefficients (Double2 lfoValue) const noexcept
    {
        // Exponential sweep around the geometric centre of [kMinHz, kMaxHz].
        const auto e = Double2 (sweep) * lfoValue;
        const auto hz = atMost (Double2 (centre) * Double2 (expFast (e.left()), expFast (e.right())), Double2 (0.45 * fs));
        const auto halfTurns = hz / Double2 (2.0 * fs);
        const auto s = sinTurns (halfTurns);
        const auto c = sinTurns (quarterTurnAhead (halfTurns));
        return (s - c) / (s + c);
    }

    double fs = 48000.0;
    double centre = 967.0, halfSpan = 1.68;
    int numStages = 6;
    double sweep = 0.0, feedback = 0.0;
    Lfo lfo;
    std::array<Double2, kMaxStages> state {};
    Double2 lastOut {};
};

} // namespace oe::dsp
