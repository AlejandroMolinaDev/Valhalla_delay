#include "dsp/core/TapeTransport.h"

#include <algorithm>

#include "dsp/modes/Modulators.h"

namespace oe::dsp
{

namespace
{
    // Rate factors: rate (Hz) = factor / delay (s). At 400 ms: wow 1 Hz, flutter 7.5 Hz.
    constexpr double kWowRateFactor = 0.4;
    constexpr double kFlutterRateFactor = 3.0;
    // Depth as a fraction of the delay time at 100 % (peak pitch deviation
    // 2*pi*factor*depth: wow ~1 %, flutter ~2 % at 100 %; the defaults give a few cents).
    constexpr double kWowDepth = 0.004;
    constexpr double kFlutterDepth = 0.0012;
    constexpr double kSpliceDipSeconds = 0.018;
} // namespace

TapeTransport::TapeTransport (std::uint32_t seed) noexcept
    : wowLfo (seed * 3u + 1u), flutterLfo (seed * 7u + 5u), clickRng (seed * 13u + 9u)
{
}

void TapeTransport::prepare (double sampleRate) noexcept
{
    fs = sampleRate;
    reset();
}

void TapeTransport::reset() noexcept
{
    wowLfo.reset();
    flutterLfo.reset();
    capstan.reset();
    splicePhase = 0.37; // first splice not right at the start
    splice = {};
}

void TapeTransport::setDelayLinked (float wow, float flutter, double mainDelaySamples) noexcept
{
    const auto delaySec = std::max (mainDelaySamples / fs, 0.005);
    wowLfo.setRate (std::clamp (kWowRateFactor / delaySec, 0.1, 4.0), fs);
    flutterLfo.setRate (std::clamp (kFlutterRateFactor / delaySec, 2.0, 25.0), fs);
    capstan.setRate (std::clamp (0.6 * kWowRateFactor / delaySec, 0.08, 3.0), fs);

    const auto maxDepth = 0.010 * fs; // never more than 10 ms
    wowDepth = std::min (static_cast<double> (wow) * kWowDepth * mainDelaySamples, maxDepth);
    capstanDepth = 0.35 * wowDepth;
    flutterDepth = std::min (static_cast<double> (flutter) * kFlutterDepth * mainDelaySamples, 0.002 * fs);
}

void TapeTransport::setFree (double rateHz, float depth01) noexcept
{
    wowLfo.setRate (rateHz, fs);
    flutterLfo.setRate (std::clamp (rateHz * 9.0, 2.0, 40.0), fs);
    wowDepth = static_cast<double> (depth01) * kMaxModDepthMs * 0.001 * fs;
    flutterDepth = 0.04 * wowDepth;
    capstanDepth = 0.0;
}

void TapeTransport::setSplice (float amount01, double mainDelaySamples) noexcept
{
    spliceAmount = std::clamp (amount01, 0.0f, 1.0f);
    const auto period = std::clamp (kSpliceLoopFactor * mainDelaySamples / fs, 0.5, 20.0);
    spliceIncrement = 1.0 / (period * fs);
    dipLength = kSpliceDipSeconds * fs * spliceIncrement;
}

} // namespace oe::dsp
