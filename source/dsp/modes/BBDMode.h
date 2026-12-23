#pragma once

#include "dsp/core/BBDModel.h"
#include "dsp/modes/IModeProcessor.h"
#include "dsp/modes/Modulators.h"

namespace oe::dsp
{

/** BBD, BBD Bright and Analog+ share the bucket-brigade model:

    | Variant    | Bandwidth                                   | Noise | Saturation        |
    |------------|---------------------------------------------|-------|-------------------|
    | BBD        | dark: Past 2.8 k / Present 3.8 k (4th order), Future 7 k "bright model" | 1.0 | op-amp + chip |
    | BBD Bright | follows the delay time (clock rate): short = bright, long = dark | 0.8 | two-stage, asymmetric |
    | Analog+    | ~2x BBD (5.6 k / 7.6 k / 12 k)              | ~1/2 (-6 dB) | thick      |

    Modulation: smoothed triangle LFO (Mod Rate / Mod Depth) -> vibrato and
    "slews". Age = chip noise level (it follows the signal dynamics through
    the compander). Era also changes the LFO shape. */
class BBDMode : public IModeProcessor
{
public:
    explicit BBDMode (Mode variant) noexcept;

    Mode id() const noexcept override { return variant; }
    void prepare (double sampleRate) override;
    void reset() noexcept override;
    void update (const ModeContext& ctx) noexcept override;

    static constexpr bool kModulated = true;
    void advanceModulation() noexcept final { mod.advance(); }
    double variation (const TapLayout& t) const noexcept { return mod.variation (t); }
    double offsetFor (double v, const TapLayout& t, double tapDelay) const noexcept { return mod.offsetFor (v, t, tapDelay); }
    double modulationSamples (const TapLayout& t, double tapDelay) noexcept final { return offsetFor (variation (t), t, tapDelay); }

    float readTap (const DelayReader& line, double d, int) noexcept final { return line.readHermite (d); }
    void postRead (float* heads, int numHeads) noexcept final { bbd.playback (heads, numHeads); }
    void readBlock (ReadBlock& b) noexcept final { runReadBlock (*this, b); }

    void processRecordBlock (float* l, float* r, int n) noexcept final { bbd.recordBlock (l, r, n); }

    double readOffsetSamples (double) const noexcept final { return 0.0; }
    double glideSeconds() const noexcept override { return 0.25; }
    double recordGroupDelaySamples() const noexcept final { return bbd.groupDelaySamples(); }

private:
    Mode variant;
    double fs = 48000.0;
    BBDModel bbd;
    PeriodicModulator mod;
};

} // namespace oe::dsp
