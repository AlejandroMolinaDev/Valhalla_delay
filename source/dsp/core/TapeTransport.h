#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "dsp/core/Lfo.h"
#include "dsp/core/Random.h"
#include "dsp/core/RandomLfo.h"
#include "dsp/core/Simd.h"
#include "dsp/modes/IModeProcessor.h"

namespace oe::dsp
{

/** Tape transport: motor speed, wow, flutter and the loop splice.

    Delay-linked mode (Tape, Tape Clean, Tape NR — variable-speed motor echoes):
    the delay time is set by the motor speed, so the speed variations scale
    with it. Wow and flutter rates are a factor of 1/delay (a slower capstan
    turns more slowly) and their depth is a fraction of the delay time; the
    resulting pitch wobble therefore keeps the same character at any delay
    time, as on the hardware, while its rate follows the delay.

    Free mode (Reel HiFi — fixed-speed studio machine): random modulation with
    Mod Rate / Mod Depth, independent of the delay time.

    Splice: a tape loop has a splice that passes the heads once per loop
    revolution (period = kSpliceLoopFactor x delay). It causes a short level
    dip and a soft click, both proportional to the signal (no output in
    silence) and to Age. */
class TapeTransport
{
public:
    static constexpr double kSpliceLoopFactor = 8.0;

    explicit TapeTransport (std::uint32_t seed = 11u) noexcept;

    void prepare (double sampleRate) noexcept;
    void reset() noexcept;

    /** Delay-linked wow / flutter (0..1 each), from the smoothed main delay. */
    void setDelayLinked (float wow, float flutter, double mainDelaySamples) noexcept;

    /** Free-running random modulation (Reel HiFi). */
    void setFree (double rateHz, float depth01) noexcept;

    /** Splice artefacts: depth 0..1 (0 = off), loop period from the delay. */
    void setSplice (float amount01, double mainDelaySamples) noexcept;

    /** Level dip and click of the splice for one sample of the record path. */
    struct Splice
    {
        float gain = 1.0f, click = 0.0f;
    };

    void advance() noexcept
    {
        wowLfo.advance();
        flutterLfo.advance();
        capstan.advance();

        // Splice envelope: raised-cosine dip of ~18 ms around phase 0 + a short click.
        splicePhase += spliceIncrement;
        if (splicePhase >= 1.0)
        {
            splicePhase -= 1.0;
            splice.click = spliceAmount;
        }

        splice.gain = 1.0f;
        if (spliceAmount > 0.0f && splicePhase < dipLength)
        {
            const auto dip = 0.5 - 0.5 * sinTurns (quarterTurnAhead (splicePhase / dipLength));
            splice.gain = 1.0f - 0.5f * spliceAmount * static_cast<float> (dip);
        }
        splice.click *= 0.92f; // ~0.3 ms decay at 48 kHz
    }

    Splice getSplice() const noexcept { return splice; }
    bool hasSplice() const noexcept { return spliceAmount > 0.0f; }

    /** Speed variation (samples) seen by a head; heads with the same phase
        offset and decorrelation share the value. */
    double speedVariation (const TapLayout& t) noexcept
    {
        const auto offset = t.phaseOffset + 4099.37 * static_cast<double> (t.decorrelation);
        const auto slot = static_cast<std::size_t> (t.slot);
        auto m = wowDepth * wowLfo.value (offset, wowCache[slot]) + flutterDepth * flutterLfo.value (offset * 1.7, flutterCache[slot]);
        if (capstanDepth > 0.0)
            m += capstanDepth * capstan.value (LfoShape::Sine, t.phaseOffset);
        return m;
    }

    /** Read-position offset of one head, from its speed variation. */
    static double readOffset (double variation, const TapLayout& t, double tapDelay) noexcept
    {
        return static_cast<double> (t.polarity) * std::min (std::abs (variation), 0.45 * tapDelay + 1.0) * (variation < 0.0 ? -1.0 : 1.0);
    }

    /** Applies the splice to a stereo record-path sample. `envelope` is the
        signal envelope (clicks scale with it). */
    Float2 applySplice (Float2 x, Double2 envelope, Splice s) noexcept
    {
        auto y = x * Float2 (s.gain);
        if (s.click > 1.0e-4f)
        {
            const auto nL = clickRng.nextBipolar();
            const auto nR = clickRng.nextBipolar();
            y += Float2 (nL, -nR) * Float2 (s.click) * Float2 (0.25f) * toFloat (envelope);
        }
        return y;
    }

private:
    double fs = 48000.0;

    RandomLfo wowLfo, flutterLfo;
    std::array<RandomLfo::Cache, kMaxTaps> wowCache, flutterCache;
    Lfo capstan;                 // periodic component of wow (capstan eccentricity)
    double wowDepth = 0.0;       // samples
    double flutterDepth = 0.0;   // samples
    double capstanDepth = 0.0;   // samples

    double splicePhase = 0.0, spliceIncrement = 0.0;
    double dipLength = 0.0;      // of the splice, in phase units
    float spliceAmount = 0.0f;
    Splice splice;
    FastRandom clickRng;
};

} // namespace oe::dsp
