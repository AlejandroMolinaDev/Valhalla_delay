#pragma once

#include "dsp/Types.h"
#include "dsp/core/BitCrusher.h"
#include "dsp/core/Filters.h"
#include "dsp/core/Saturation.h"

namespace oe::dsp
{

/** The 80s floating-point converter colouring shared by Digital and the
    Pitch modes: anti-alias low-pass -> converter curve -> mantissa rounding.

    Era: Past = 9 kHz 4th-order + hard converter knee; Present = 14 kHz
    2nd-order + soft tanh curve; Future = 19.5 kHz 2nd-order + very clean curve. */
class DigitalColor
{
public:
    void prepare (double sampleRate) noexcept
    {
        fs = sampleRate;
        lastEra = -1;
        reset();
    }

    void reset() noexcept
    {
        antiAlias.reset();
    }

    /** bits: converter bits (24 = transparent). */
    void update (Era era, int bits) noexcept
    {
        crusher.setBits (bits);
        const auto e = static_cast<int> (era);
        if (e == lastEra)
            return;
        lastEra = e;
        double cutoff = 14000.0;
        int order = 2;
        switch (era)
        {
            case Era::Past:    cutoff = 9000.0;  order = 4; curve = SatCurve::Converter; break;
            case Era::Present: cutoff = 14000.0; order = 2; curve = SatCurve::Soft;      break;
            case Era::Future:  cutoff = 19500.0; order = 2; curve = SatCurve::Clean;     break;
        }
        antiAlias.setup (cutoff, order, fs);
    }

    void processBlock (float* l, float* r, int n) noexcept
    {
        auto filter = antiAlias;
        for (int i = 0; i < n; ++i)
        {
            const auto y = crusher.process (saturate (curve, toFloat (filter.process (toDouble (Float2 (l[i], r[i]))))));
            l[i] = y.left();
            r[i] = y.right();
        }
        antiAlias = filter;
    }

    double groupDelaySamples() const noexcept { return antiAlias.groupDelaySamples(); }
    int bits() const noexcept { return crusher.getBits(); }

private:
    double fs = 48000.0;
    int lastEra = -1;
    StereoButterworth antiAlias;
    BitCrusher crusher;
    SatCurve curve = SatCurve::Soft;
};

} // namespace oe::dsp
