#include "dsp/core/LoopEQ.h"

#include <algorithm>
#include <cmath>

namespace oe::dsp
{

void LoopEQ::prepare (double newSampleRate)
{
    sampleRate = newSampleRate;
    lastLow = lastHigh = -1.0;
    settled = false;
    reset();
}

void LoopEQ::reset() noexcept
{
    hp.reset();
    lp.reset();
}

void LoopEQ::setCutoffs (float lowCutHz, float highCutHz, bool snap) noexcept
{
    if (lowCutHz != lowCut || highCutHz != highCut)
    {
        lowCut = lowCutHz;
        highCut = highCutHz;
        lowTargetLog = std::log2 (std::clamp (static_cast<double> (lowCutHz), 10.0, 2000.0));
        highTargetLog = std::log2 (std::clamp (static_cast<double> (highCutHz), 200.0, 20000.0));
        settled = false;
    }

    if (settled && ! snap)
        return;

    const auto previousLow = lowLog, previousHigh = highLog;
    if (snap)
    {
        lowLog = lowTargetLog;
        highLog = highTargetLog;
    }
    else
    {
        // ~25 ms glide at a 32-sample control rate (independent of block size).
        constexpr double k = 0.08;
        lowLog += k * (lowTargetLog - lowLog);
        highLog += k * (highTargetLog - highLog);
    }

    updateCoefficients();
    settled = lowLog == previousLow && highLog == previousHigh; // the one-poles stopped moving
}

void LoopEQ::updateCoefficients() noexcept
{
    const auto lo = std::exp2 (lowLog);
    const auto hi = std::exp2 (highLog);
    if (std::abs (lo - lastLow) > 1.0e-6 * lo)
    {
        hp.setup (lo, 0.7071068, sampleRate);
        lastLow = lo;
    }
    if (std::abs (hi - lastHigh) > 1.0e-6 * hi)
    {
        lp.setup (hi, 0.7071068, sampleRate);
        lastHigh = hi;
        groupDelay = lowpassGroupDelay (hi, 0.7071068, sampleRate);
    }
}

} // namespace oe::dsp
