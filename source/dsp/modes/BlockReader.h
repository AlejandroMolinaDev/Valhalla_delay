#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "dsp/modes/IModeProcessor.h"

namespace oe::dsp
{

/** Position (samples) at which a head reads the delay line: nominal delay +
    modulation, minus everything that would make the echo late. */
inline double readPosition (double tapDelay, double modulation, double readerDelay, double filterDelay,
                            double loopEqDelay, double diffusionDelay, double maxReadDelay) noexcept
{
    const auto offset = readerDelay + filterDelay + loopEqDelay + diffusionDelay;
    return std::clamp (tapDelay + modulation - offset, 0.0, maxReadDelay);
}

/** Block version of the engine's per-sample read, instantiated in each mode
    so that the mode's own methods are inlined (one virtual call per block
    instead of four per head and sample).

    The mode must provide, as non-virtual or final methods:
      kModulated            whether it moves the read heads
      variation (layout)    modulation value shared by heads with the same phase
      offsetFor (variation, layout, tapDelay) */
template <typename ModeType>
void runReadBlock (ModeType& mode, ReadBlock& b) noexcept
{
    const auto& plan = *b.plan;
    const auto numTaps = static_cast<std::size_t> (plan.numTaps);
    const auto filterDelay = mode.recordGroupDelaySamples();
    std::array<double, kMaxTaps> variation {};

    for (int i = 0; i < b.n; ++i)
    {
        mode.advanceModulation();
        const DelayReader readers[2] { (*b.lines)[0].reader (static_cast<std::uint32_t> (i + 1)),
                                       (*b.lines)[1].reader (static_cast<std::uint32_t> (i + 1)) };
        auto* row = b.heads[i].data();

        for (std::size_t t = 0; t < numTaps; ++t)
        {
            const auto delay = b.tapDelay[t][i];
            double modulation = 0.0;
            if constexpr (ModeType::kModulated)
            {
                const auto& layout = plan.layout[t];
                const auto source = static_cast<std::size_t> (layout.source);
                variation[t] = source == t ? mode.variation (layout) : variation[source];
                modulation = mode.offsetFor (variation[t], layout, delay);
            }
            const auto d = readPosition (delay, modulation, mode.readOffsetSamples (delay), filterDelay,
                                         b.loopEqDelay, b.diffusionDelay[i], b.maxReadDelay);
            row[t] = mode.readTap (readers[plan.line[t]], d, static_cast<int> (t));
        }
        mode.postRead (row, plan.numTaps);
    }
}

} // namespace oe::dsp
