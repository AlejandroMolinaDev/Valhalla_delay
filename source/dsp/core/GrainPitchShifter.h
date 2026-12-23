#pragma once

#include <array>
#include <cmath>

#include "dsp/core/FastMath.h"
#include "dsp/core/FractionalDelayLine.h"

namespace oe::dsp
{

/** Grain window: smoothstep of a triangle. C1-smooth, and two grains half a
    period apart sum to exactly 1 (smoothstep(1 - x) = 1 - smoothstep(x)),
    like a Hann window but without a sin() per grain and per sample. */
inline double grainWindow (double phase) noexcept
{
    const auto tri = 1.0 - std::abs (2.0 * phase - 1.0);
    return tri * tri * (3.0 - 2.0 * tri);
}

/** Granular (delay-line) pitch shifter that reads straight from the echo's
    delay line, so it adds no latency of its own.

    Two grains per read head, half a window apart. Each grain's extra delay
    o = phase x W ramps at (1 - ratio) samples per sample, so the read point
    moves at `ratio` x real time (the pitch shift), and wraps every window;
    a smooth window per grain (smoothstep of a triangle) makes the two gains
    sum to exactly 1, so the splices are click-free. The average extra delay is W / 2; the mode
    reports it so the engine reads that much earlier and the echo stays on
    time. Ratios are set per channel (L / R detune); taps with an even index
    read the left line, odd ones the right line (all Styles). */
class GrainPitchShifter
{
public:
    void prepare (double /*sampleRate*/) noexcept { reset(); }

    void reset() noexcept
    {
        for (auto& ch : grains)
        {
            ch[0].phase = 0.0;
            ch[1].phase = 0.5;
        }
        refresh();
    }

    void setRatios (double left, double right) noexcept
    {
        ratio = { left, right };
        updateSteps();
    }

    /** Grain window length in samples (>= 64). */
    void setWindow (double samples) noexcept
    {
        window = samples < 64.0 ? 64.0 : samples;
        updateSteps();
    }
    double getWindow() const noexcept { return window; }

    /** Advances the grains by one sample. Every head of a channel shares the
        same grain phases, so there are two sets (L, R), not one per head. */
    void advance() noexcept
    {
        for (std::size_t c = 0; c < 2; ++c)
            for (auto& g : grains[c])
                g.phase = wrapPhase (g.phase + step[c]); // |step| < 1
        refresh();
    }

    /** Pitch-shifted read around `delay` (already reduced by window / 2 by the engine). */
    float read (const DelayReader& line, double delay, int tap) const noexcept
    {
        const auto& g = grains[static_cast<std::size_t> (tap & 1)];
        return g[0].gain * line.readHermite (delay + g[0].offset) + g[1].gain * line.readHermite (delay + g[1].offset);
    }

private:
    struct Grain
    {
        double phase = 0.0, offset = 0.0;
        float gain = 0.0f;
    };

    void updateSteps() noexcept { step = { (1.0 - ratio[0]) / window, (1.0 - ratio[1]) / window }; }

    /** Window gain and extra delay of each grain, shared by all the heads. */
    void refresh() noexcept
    {
        for (auto& ch : grains)
            for (auto& g : ch)
            {
                g.offset = g.phase * window;
                g.gain = static_cast<float> (grainWindow (g.phase));
            }
    }

    double window = 2880.0;
    std::array<double, 2> ratio { 1.0, 1.0 }, step {};
    std::array<std::array<Grain, 2>, 2> grains {};
};

} // namespace oe::dsp
