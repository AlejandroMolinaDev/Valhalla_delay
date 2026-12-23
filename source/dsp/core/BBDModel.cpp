#include "dsp/core/BBDModel.h"

#include <algorithm>
#include <cmath>

namespace oe::dsp
{

namespace
{
    constexpr float kCompanderRef = 0.1f;   // -20 dBFS: unity point of the compander
    constexpr float kChipHeadroom = 3.0f;   // chip clips at ~0.33 in the compressed domain
} // namespace

BBDModel::BBDModel (std::uint32_t seed) noexcept
{
    rng[0].setSeed (seed * 2654435761u + 1u);
    rng[1].setSeed (seed * 2246822519u + 7u);
}

void BBDModel::prepare (double sampleRate) noexcept
{
    fs = sampleRate;
    compressor.setup (fs, 4.0, 60.0, kCompanderRef);
    // The decoder's detector is a little slower: the pair never tracks perfectly.
    for (auto& e : expander)
        e.setup (fs, 6.0, 80.0, kCompanderRef);
    gate.setup (fs, 1.0, 60.0);
    noiseTilt.setup (900.0, fs);
    lastCutoff = -1.0;
    reset();
}

void BBDModel::reset() noexcept
{
    antiAlias.reset();
    for (auto& f : reconstruction)
        f.reset();
    compressor.reset();
    for (auto& e : expander)
        e.reset();
    gate.reset();
    noiseTilt.reset();
    clock.reset();
}

void BBDModel::setBandwidth (double cutoffHz, int order) noexcept
{
    if (std::abs (cutoffHz - lastCutoff) < 0.5 && order == lastOrder)
        return;
    lastCutoff = cutoffHz;
    lastOrder = order;
    antiAlias.setup (cutoffHz, order, fs);
    for (auto& f : reconstruction)
        f.setup (cutoffHz, order, fs);
    filterGroupDelay = antiAlias.groupDelaySamples();
}

void BBDModel::setNoise (float amount, double clockHz) noexcept
{
    noiseAmount = std::max (0.0f, amount);
    clock.setRate (std::clamp (clockHz, 2000.0, 0.45 * fs), fs);
}

void BBDModel::setCurves (SatCurve input, SatCurve chip) noexcept
{
    inCurve = input;
    chipCurve = chip;
}

void BBDModel::recordBlock (float* l, float* r, int n) noexcept
{
    auto aa = antiAlias;
    auto comp = compressor;
    auto signalGate = gate;

    for (int i = 0; i < n; ++i)
    {
        const Float2 x (l[i], r[i]);
        const auto env = signalGate.process (x);

        auto y = saturate (inCurve, x);                                        // input buffer
        y = toFloat (aa.process (toDouble (y)));
        y = comp.process (y);                                                  // 2:1
        y = saturate (chipCurve, y * Float2 (kChipHeadroom)) / Float2 (kChipHeadroom); // chip clipping

        if (noiseAmount > 0.0f)
        {
            // Hiss + clock leakage, gated by the signal (silent in silence).
            const auto g = toFloat (atMost (env * Double2 (30.0), Double2 (1.0)));
            const Float2 white (rng[0].nextBipolar(), rng[1].nextBipolar());
            const auto hiss = toFloat (noiseTilt.highpass (toDouble (white)));
            clock.advance();
            const Double2 p (clock.getPhase());
            const auto tone = toFloat (sinTurns (Double2 (p.left(), quarterTurnAhead (p.right()))));
            y += g * Float2 (noiseAmount) * (Float2 (0.006f) * hiss + Float2 (0.0015f) * tone);
        }

        l[i] = y.left();
        r[i] = y.right();
    }

    antiAlias = aa;
    compressor = comp;
    gate = signalGate;
}

} // namespace oe::dsp
