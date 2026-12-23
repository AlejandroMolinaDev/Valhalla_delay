#include "dsp/core/FrequencyShifter.h"

#include <complex>

#include "dsp/core/Lfo.h"

namespace oe::dsp
{

namespace
{
    // 90° phase-difference all-pass network (two chains of z^-2 sections).
    constexpr std::array<double, 4> kPathA { 0.6923878, 0.9360654322959, 0.9882295226860, 0.9987488452737 };
    constexpr std::array<double, 4> kPathB { 0.4021921162426, 0.8561710882420, 0.9722909545651, 0.9952884791278 };

    /** Group delay (samples) of path A + one sample of delay at angular frequency w. */
    double pathAGroupDelay (double w)
    {
        auto phaseAt = [] (double omega)
        {
            std::complex<double> h { 1.0, 0.0 };
            const auto z2 = std::polar (1.0, -2.0 * omega);
            for (const auto a : kPathA)
            {
                const auto a2 = a * a;
                h *= (a2 - z2) / (1.0 - a2 * z2);
            }
            h *= std::polar (1.0, -omega); // the extra unit delay on path A
            return std::arg (h);
        };
        constexpr double dw = 1.0e-4;
        auto dphi = phaseAt (w + dw) - phaseAt (w - dw);
        while (dphi > kPi)
            dphi -= kTwoPi;
        while (dphi < -kPi)
            dphi += kTwoPi;
        return -dphi / (2.0 * dw);
    }
} // namespace

void FrequencyShifter::prepare (double sampleRate) noexcept
{
    fs = sampleRate;
    for (std::size_t i = 0; i < pathA.size(); ++i)
    {
        pathA[i].a2 = kPathA[i] * kPathA[i];
        pathB[i].a2 = kPathB[i] * kPathB[i];
    }
    groupDelay = pathAGroupDelay (kTwoPi * 1000.0 / fs);
    reset();
}

void FrequencyShifter::reset() noexcept
{
    for (auto* path : { &pathA, &pathB })
        for (auto& s : *path)
            s.x1 = s.x2 = s.y1 = s.y2 = Double2 (0.0);
    delayedA = Double2 (0.0);
    phase = Double2 (0.0, 0.25);
}

} // namespace oe::dsp
