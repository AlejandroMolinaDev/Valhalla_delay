#include "dsp/modes/GhostShiftMode.h"

#include <algorithm>
#include <cmath>

namespace oe::dsp
{

void GhostShiftMode::prepare (double sampleRate)
{
    fs = sampleRate;
    shifter.prepare (fs);
    wow.prepare (fs);
    wow.update (0.35, 0.00015 * fs); // subtle fixed hi-fi transport drift
    noiseHp.setup (1200.0, fs);
    env.setup (fs, 1.0, 50.0);
    lastHf = -1.0;
    reset();
}

void GhostShiftMode::reset() noexcept
{
    shifter.reset();
    wow.reset();
    gapLoss.reset();
    noiseHp.reset();
    env.reset();
    apState.fill (Double2 (0.0));
}

double GhostShiftMode::dispersionGroupDelay (double w) const noexcept
{
    // First-order all-pass (a + z^-1) / (1 + a z^-1): tau = (1 - a^2) / (1 + 2a cos w + a^2).
    const auto a = dispersionCoeff;
    return static_cast<double> (dispersionStages) * (1.0 - a * a) / (1.0 + 2.0 * a * std::cos (w) + a * a);
}

void GhostShiftMode::update (const ModeContext& ctx) noexcept
{
    shifter.setShift (static_cast<double> (ctx.freqShiftHz), static_cast<double> (ctx.freqDetuneHz));

    const auto hf = std::min (ctx.era == Era::Past ? 12000.0 : (ctx.era == Era::Present ? 16000.0 : 19000.0), 0.45 * fs);
    if (std::abs (hf - lastHf) > 0.5)
    {
        gapLoss.setup (hf, 0.7071, fs);
        lastHf = hf;
    }

    // Era -> dispersion; strength follows the Diffusion amount.
    const auto strength = 0.3 + 0.7 * static_cast<double> (ctx.diffAmount);
    switch (ctx.era)
    {
        case Era::Past:    dispersionStages = 0;  dispersionCoeff = 0.0; break;
        case Era::Present: dispersionStages = 12; dispersionCoeff = -(0.55 + 0.30 * strength); break;
        case Era::Future:  dispersionStages = 32; dispersionCoeff = -(0.70 + 0.22 * strength); break;
    }

    noiseAmount = ctx.age * 0.4f * 0.02f;

    // Keep the 1 kHz region on the delay grid (lows arrive later, highs earlier).
    const auto w1k = kTwoPi * 1000.0 / fs;
    groupDelay = lowpassGroupDelay (hf, 0.7071, fs) + shifter.groupDelaySamples()
               + (dispersionStages > 0 ? dispersionGroupDelay (w1k) : 0.0);
}

void GhostShiftMode::processRecordBlock (float* l, float* r, int n) noexcept
{
    // Tape stage and frequency shifter.
    auto follower = env;
    auto gap = gapLoss;
    for (int i = 0; i < n; ++i)
    {
        const Float2 x (l[i], r[i]);
        const auto e = follower.process (x);
        auto y = toFloat (gap.lowpass (toDouble (shaper.process (x))));
        if (noiseAmount > 0.0f)
        {
            const Float2 white (rng[0].nextBipolar(), rng[1].nextBipolar());
            y += Float2 (noiseAmount) * toFloat (e) * toFloat (noiseHp.highpass (toDouble (white)));
        }
        y = shifter.process (y);
        l[i] = y.left();
        r[i] = y.right();
    }
    env = follower;
    gapLoss = gap;

    if (dispersionStages == 0)
        return;

    // Dispersion chain. Transposed direct form II all-pass: y = a x + s; s = x - a y.
    const Double2 a (dispersionCoeff);
    for (int i = 0; i < n; ++i)
    {
        auto x = toDouble (Float2 (l[i], r[i]));
        for (int k = 0; k < dispersionStages; ++k)
        {
            auto& z = apState[static_cast<std::size_t> (k)];
            const auto y = a * x + z;
            z = x - a * y;
            x = y;
        }
        const auto out = toFloat (x);
        l[i] = out.left();
        r[i] = out.right();
    }
}

} // namespace oe::dsp
