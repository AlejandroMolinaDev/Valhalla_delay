#pragma once

#include <algorithm>
#include <cmath>

#include "dsp/core/Lfo.h"
#include "dsp/core/Simd.h"

namespace oe::dsp
{

/** Clamps a cutoff to a safe range below Nyquist for the bilinear prewarp. */
inline double safeCutoff (double hz, double sampleRate) noexcept
{
    return std::clamp (hz, 1.0, 0.49 * sampleRate);
}

/** DC group delay (samples) of a bilinear-transformed 2nd-order low-pass
    section: tau = 1 / (2 Q tan(pi fc / fs)). Used to keep echoes on time
    although the in-loop filters delay the signal by a few samples. */
inline double lowpassGroupDelay (double cutoffHz, double q, double sampleRate) noexcept
{
    return 1.0 / (2.0 * q * std::tan (kPi * safeCutoff (cutoffHz, sampleRate) / sampleRate));
}

/** Same for a first-order (6 dB/oct) low-pass: tau = 1 / (2 tan(pi fc / fs)). */
inline double onePoleGroupDelay (double cutoffHz, double sampleRate) noexcept
{
    return 0.5 / std::tan (kPi * safeCutoff (cutoffHz, sampleRate) / sampleRate);
}

// The filters are templates on the signal type: `double` = one channel,
// `Double2` = left and right processed in parallel with shared coefficients
// (bit-identical to two mono filters). State and coefficients are always in
// double precision. In block loops, work on a local copy of the filter and
// store it back afterwards: the state then lives in registers.

/** Topology-preserving-transform state variable filter (Zavalishin / Simper).
    Stable under fast modulation; double state for the long recursive loop filters. */
template <typename T>
class BasicSvf
{
public:
    struct Outputs
    {
        T lp, bp, hp;
    };

    void setup (double cutoffHz, double q, double sampleRate) noexcept
    {
        g = std::tan (kPi * safeCutoff (cutoffHz, sampleRate) / sampleRate);
        k = 1.0 / std::max (q, 0.05);
        a1 = 1.0 / (1.0 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }

    void reset() noexcept { ic1 = ic2 = T (0.0); }

    Outputs process (T x) noexcept
    {
        const auto v3 = x - ic2;
        const auto v1 = T (a1) * ic1 + T (a2) * v3;
        const auto v2 = ic2 + T (a2) * ic1 + T (a3) * v3;
        ic1 = T (2.0) * v1 - ic1;
        ic2 = T (2.0) * v2 - ic2;
        return { v2, v1, x - T (k) * v1 - v2 };
    }

    T lowpass (T x) noexcept { return process (x).lp; }
    T highpass (T x) noexcept { return process (x).hp; }
    T bandpass (T x) noexcept { return process (x).bp; }

private:
    double g = 0.0, k = 1.4142, a1 = 1.0, a2 = 0.0, a3 = 0.0;
    T ic1 {}, ic2 {};
};

using Svf = BasicSvf<double>;
using StereoSvf = BasicSvf<Double2>;

/** TPT one-pole (6 dB/oct) low/high pass. */
template <typename T>
class BasicOnePole
{
public:
    void setup (double cutoffHz, double sampleRate) noexcept
    {
        const auto g = std::tan (kPi * safeCutoff (cutoffHz, sampleRate) / sampleRate);
        coeff = g / (1.0 + g);
    }

    void reset() noexcept { s = T (0.0); }

    T lowpass (T x) noexcept
    {
        const auto v = T (coeff) * (x - s);
        const auto y = v + s;
        s = y + v;
        return y;
    }

    T highpass (T x) noexcept { return x - lowpass (x); }

private:
    double coeff = 0.0;
    T s {};
};

using OnePole = BasicOnePole<double>;
using StereoOnePole = BasicOnePole<Double2>;

/** First-order stereo DC blocker (~5 Hz), keeps the feedback loop centred. */
class StereoDcBlocker
{
public:
    void setup (double sampleRate, double cutoffHz = 5.0) noexcept
    {
        r = std::exp (-kTwoPi * cutoffHz / sampleRate);
    }

    void reset() noexcept { x1 = y1 = Double2 (0.0); }

    Double2 process (Double2 x) noexcept
    {
        const auto y = x - x1 + Double2 (r) * y1;
        x1 = x;
        y1 = y;
        return y;
    }

private:
    double r = 0.9995;
    Double2 x1 {}, y1 {};
};

/** Stereo Butterworth low-pass of order 2 or 4 (cascaded SVFs). */
class StereoButterworth
{
public:
    void setup (double cutoffHz, int order, double sampleRate) noexcept
    {
        fourthOrder = order >= 4;
        if (fourthOrder)
        {
            s1.setup (cutoffHz, 0.5411961, sampleRate);
            s2.setup (cutoffHz, 1.3065630, sampleRate);
            groupDelay = lowpassGroupDelay (cutoffHz, 0.5411961, sampleRate)
                       + lowpassGroupDelay (cutoffHz, 1.3065630, sampleRate);
        }
        else
        {
            s1.setup (cutoffHz, 0.7071068, sampleRate);
            groupDelay = lowpassGroupDelay (cutoffHz, 0.7071068, sampleRate);
        }
    }

    double groupDelaySamples() const noexcept { return groupDelay; }

    void reset() noexcept
    {
        s1.reset();
        s2.reset();
    }

    Double2 process (Double2 x) noexcept
    {
        auto y = s1.lowpass (x);
        if (fourthOrder)
            y = s2.lowpass (y);
        return y;
    }

private:
    StereoSvf s1, s2;
    bool fourthOrder = false;
    double groupDelay = 0.0;
};

} // namespace oe::dsp
