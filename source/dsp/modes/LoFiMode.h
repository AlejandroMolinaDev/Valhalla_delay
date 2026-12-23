#pragma once

#include <algorithm>
#include <cmath>

#include "dsp/core/BitCrusher.h"
#include "dsp/core/Downsampler.h"
#include "dsp/core/Filters.h"
#include "dsp/core/Saturation.h"
#include "dsp/modes/IModeProcessor.h"
#include "dsp/modes/Modulators.h"

namespace oe::dsp
{

/** LoFi: extreme degradation.

    Record chain: converter clipping -> (optional anti-alias filter) ->
    fractional sample-and-hold rate reduction -> linear bit crushing -> a
    band-limiting low-pass. Age = amount of rate reduction / aliasing:
    hold rate = host rate x (1/32)^Age (0 % = no reduction, 100 % = 1/32).

    Era = the anti-alias filter and the converter word length:
    Past = no anti-alias filter (raw aliasing), 8 bits; Present = gentle
    1-pole filter at the new Nyquist, 10 bits; Future = 4th-order filter at
    0.45 x the new rate, 12 bits. */
class LoFiMode final : public IModeProcessor
{
public:
    Mode id() const noexcept override { return Mode::LoFi; }

    void prepare (double sampleRate) override
    {
        fs = sampleRate;
        mod.prepare (fs);
        bandLimit.setup (std::min (6500.0, 0.45 * fs), 2, fs);
        lastAa = -1.0;
        reset();
    }

    void reset() noexcept override
    {
        hold.reset();
        antiAliasSoft.reset();
        antiAliasHard.reset();
        bandLimit.reset();
        mod.reset();
    }

    void update (const ModeContext& ctx) noexcept override
    {
        const auto ratio = std::pow (1.0 / 32.0, static_cast<double> (ctx.age));
        hold.setRatio (ratio);

        era = ctx.era;
        quantizer.setBits (era == Era::Past ? 8.0f : (era == Era::Present ? 10.0f : 12.0f));

        const auto newRate = ratio * fs;
        const auto aa = era == Era::Future ? 0.45 * newRate : 0.5 * newRate;
        if (std::abs (aa - lastAa) > 0.5)
        {
            antiAliasSoft.setup (aa, fs);
            antiAliasHard.setup (aa, 4, fs);
            lastAa = aa;
        }

        aaDelay = era == Era::Present ? onePoleGroupDelay (aa, fs)
                : era == Era::Future  ? antiAliasHard.groupDelaySamples()
                                      : 0.0;
        groupDelay = hold.averageDelay() + aaDelay + bandLimit.groupDelaySamples();

        mod.update (static_cast<double> (ctx.modRateHz), static_cast<double> (ctx.modDepth), LfoShape::Triangle);
    }

    static constexpr bool kModulated = true;
    void advanceModulation() noexcept override { mod.advance(); }
    double variation (const TapLayout& t) const noexcept { return mod.variation (t); }
    double offsetFor (double v, const TapLayout& t, double tapDelay) const noexcept { return mod.offsetFor (v, t, tapDelay); }
    double modulationSamples (const TapLayout& t, double tapDelay) noexcept override { return offsetFor (variation (t), t, tapDelay); }
    void readBlock (ReadBlock& b) noexcept override { runReadBlock (*this, b); }

    void processRecordBlock (float* l, float* r, int n) noexcept override
    {
        for (int i = 0; i < n; ++i)
        {
            auto y = saturate (SatCurve::Converter, Float2 (l[i], r[i]));
            if (era == Era::Present)
                y = toFloat (antiAliasSoft.lowpass (toDouble (y)));
            else if (era == Era::Future)
                y = toFloat (antiAliasHard.process (toDouble (y)));
            y = hold.process (y);
            y = Float2 (quantizer.process (y.left()), quantizer.process (y.right()));
            y = toFloat (bandLimit.process (toDouble (y)));
            l[i] = y.left();
            r[i] = y.right();
        }
    }

    double glideSeconds() const noexcept override { return 0.12; }
    bool isDigital() const noexcept override { return true; }
    double recordGroupDelaySamples() const noexcept override { return groupDelay; }

private:
    double fs = 48000.0;
    Era era = Era::Present;
    double lastAa = -1.0, aaDelay = 0.0, groupDelay = 0.0;
    Downsampler hold;
    LinearQuantizer quantizer;
    StereoOnePole antiAliasSoft;
    StereoButterworth antiAliasHard, bandLimit;
    PeriodicModulator mod;
};

} // namespace oe::dsp
