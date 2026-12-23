#pragma once

#include <array>
#include <cstdint>

#include "dsp/Types.h"

namespace oe::dsp
{

/** How a tap relates to the modulation source (set by the Style). */
struct TapLayout
{
    double phaseOffset = 0.0;        // in LFO cycles (periodic) or random steps
    float polarity = 1.0f;           // -1 = anti-phase
    std::uint32_t decorrelation = 0; // >0: independent random stream (Quad taps)
    int slot = 0;                    // tap index (cache slot), set by TapPlan::finish
    int source = 0;                  // first tap with the same modulation value, set by TapPlan::finish
};

/** Read heads requested by a Style for the current control period. */
struct TapPlan
{
    int numTaps = 2; // 2, or 8 (Quad); even taps read the left line, odd ones the right line
    std::array<double, kMaxTaps> delay {};     // target delay, samples
    std::array<int, kMaxTaps> line {};         // 0 = left delay line, 1 = right
    std::array<TapLayout, kMaxTaps> layout {}; // modulation relationship
    double mainDelay = 0.0;                    // drives tape speed / BBD clock tracking

    /** Derives the per-tap indices once the Style has filled the plan. */
    void finish() noexcept
    {
        for (int t = 0; t < numTaps; ++t)
        {
            auto& l = layout[static_cast<std::size_t> (t)];
            l.slot = l.source = t;
            for (int s = 0; s < t; ++s)
            {
                const auto& other = layout[static_cast<std::size_t> (s)];
                if (identical (other.phaseOffset, l.phaseOffset) && other.decorrelation == l.decorrelation)
                {
                    l.source = s;
                    break;
                }
            }
        }
    }
};

} // namespace oe::dsp
