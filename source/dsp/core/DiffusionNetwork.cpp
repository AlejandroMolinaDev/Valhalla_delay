#include "dsp/core/DiffusionNetwork.h"

#include <algorithm>
#include <cmath>

namespace oe::dsp
{

namespace
{
    // Stage delays as fractions of the total (mutually incommensurate, sum = 1).
    constexpr std::array<double, DiffusionNetwork::kStages> kRatios { 0.043, 0.067, 0.089, 0.113,
                                                                      0.131, 0.157, 0.181, 0.219 };
    // Right channel: slightly detuned ratios for stereo decorrelation.
    constexpr std::array<double, DiffusionNetwork::kStages> kRightSkew { 1.031, 0.973, 1.019, 0.987,
                                                                         1.023, 0.979, 1.011, 0.991 };
    constexpr double kMinTotalSeconds = 0.001;
    constexpr double kMaxTotalSeconds = 20.0;
} // namespace

double DiffusionNetwork::gainForAmount (double amount01) noexcept
{
    // Calibrated (tests/dsp/Phase3Tests.cpp): 68 % -> equal attack/decay,
    // 91 % -> dense reverb with Feedback 0 %.
    const auto a = std::clamp (amount01, 0.0, 1.0);
    return 0.866 * std::pow (a, 1.53); // g(0.68) = 0.48, g(0.91) = 0.75
}

void DiffusionNetwork::prepare (double sampleRate, double maxSeconds)
{
    fs = sampleRate;
    const auto total = maxSeconds * fs;
    largestBuffer = 0;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < kStages; ++i)
        {
            auto& s = stages[static_cast<std::size_t> (ch)][static_cast<std::size_t> (i)];
            const auto ratio = kRatios[static_cast<std::size_t> (i)] * (ch == 1 ? kRightSkew[static_cast<std::size_t> (i)] : 1.0);
            s.maxDelay = std::max (4.0, ratio * total * 1.04);
            const auto size = static_cast<std::size_t> (std::ceil (s.maxDelay + 0.01 * fs)) + 4;
            if (s.buffer.size() != size)
                std::vector<float> (size, 0.0f).swap (s.buffer); // also frees the old block when shrinking
            largestBuffer = std::max (largestBuffer, static_cast<std::uint32_t> (size));
            s.lfo.setSeed (static_cast<std::uint32_t> (101 + 17 * i + 1009 * ch));
            // Advanced once every kModDecimation samples (slow drift, 0.2-0.8 Hz).
            s.lfo.setRate (0.21 + 0.07 * i + 0.03 * ch, fs / kModDecimation);
        }

    gCoeff = 1.0 - std::exp (-1.0 / (0.03 * fs));
    delayCoeff = 1.0 - std::exp (-1.0 / (0.12 * fs));
    mixStep = 1.0 / (0.03 * fs);
    reset();
}

void DiffusionNetwork::reset() noexcept
{
    for (auto& ch : stages)
        for (auto& s : ch)
        {
            s.write = 0;
            s.delay = s.target;
            s.lfo.reset();
            s.modNow = s.modStep = 0.0;
        }
    recorded = 0;
    samplesToTick = 0;
    g = gTarget;
    mix = mixTarget;
    active = mix > 0.0;
}

void DiffusionNetwork::setParameters (float amount01, float size01, double referenceDelay, bool snap) noexcept
{
    gTarget = gainForAmount (static_cast<double> (amount01));
    mixTarget = amount01 > 0.0f ? 1.0 : 0.0;

    const auto size = static_cast<double> (std::clamp (size01, 0.0f, 1.0f));
    const auto frac = 0.01 + 0.99 * size * size;
    totalDelay = std::clamp (frac * referenceDelay, kMinTotalSeconds * fs, kMaxTotalSeconds * fs);

    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < kStages; ++i)
        {
            auto& s = stages[static_cast<std::size_t> (ch)][static_cast<std::size_t> (i)];
            const auto ratio = kRatios[static_cast<std::size_t> (i)] * (ch == 1 ? kRightSkew[static_cast<std::size_t> (i)] : 1.0);
            s.target = std::clamp (ratio * totalDelay, 1.0, s.maxDelay);
            s.modDepth = std::min (0.0002 * fs + 0.002 * s.target, 0.25 * s.target);
            if (snap)
                s.delay = s.target;
        }

    if (snap)
    {
        g = gTarget;
        mix = mixTarget;
    }
    if (mixTarget > 0.0)
        active = true;
}

void DiffusionNetwork::tickModulation() noexcept
{
    for (auto& ch : stages)
        for (auto& s : ch)
        {
            s.lfo.advance();
            s.modStep = (s.lfo.value (0.0, s.lfoCache) - s.modNow) / static_cast<double> (kModDecimation);
        }
}

void DiffusionNetwork::advanceBlock (double* compensationOut, int n) noexcept
{
    processCount += static_cast<std::uint64_t> (n);

    for (int i = 0; i < n; ++i)
    {
        g += gCoeff * (gTarget - g);
        gains[i] = static_cast<float> (g);
        compensationOut[i] = 0.0;
    }

    for (int start = 0; start < n;)
    {
        if (samplesToTick <= 0)
        {
            samplesToTick = kModDecimation;
            tickModulation();
        }
        const auto end = std::min (n, start + samplesToTick);
        samplesToTick -= end - start;

        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t k = 0; k < static_cast<std::size_t> (kStages); ++k)
            {
                auto& s = stages[ch][k];
                auto delay = s.delay, modNow = s.modNow;
                for (int i = start; i < end; ++i)
                {
                    delay += delayCoeff * (s.target - delay);
                    modNow += s.modStep;
                    readDelays[ch][k][i] = std::clamp (delay + s.modDepth * modNow, 1.0, s.maxDelay);
                    if (ch == 0)
                        compensationOut[i] += delay;
                }
                s.delay = delay;
                s.modNow = modNow;
            }
        start = end;
    }

    for (int i = 0; i < n; ++i)
        compensationOut[i] = mix * compensationOut[i];
    compensation = compensationOut[n - 1];
}

template <bool FullyRecorded>
void DiffusionNetwork::processStage (Stage& s, const double* readDelay, float* x, int n) noexcept
{
    auto* const data = s.buffer.data();
    const auto size = static_cast<std::uint32_t> (s.buffer.size());
    auto write = s.write;

    for (int i = 0; i < n; ++i)
    {
        // Fractional read of the delayed state v[n - d] (linear interpolation).
        const auto d = readDelay[i];
        const auto di = static_cast<std::uint32_t> (d);
        const auto f = static_cast<float> (d - static_cast<double> (di));
        const auto i0 = write >= di ? write - di : write + size - di;
        const auto i1 = i0 == 0 ? size - 1u : i0 - 1u;
        auto y0 = data[i0], y1 = data[i1];
        if constexpr (! FullyRecorded)
        {
            const auto available = recorded + static_cast<std::uint32_t> (i);
            y0 = di < available ? y0 : 0.0f;
            y1 = di + 1u < available ? y1 : 0.0f;
        }
        const auto delayed = y0 + f * (y1 - y0);

        // Schroeder all-pass, single delay element form: v = x + g*v[n-d]; y = -g*v + v[n-d].
        const auto v = x[i] + gains[i] * delayed;
        if (++write == size)
            write = 0;
        data[write] = v;
        x[i] = delayed - gains[i] * v;
    }
    s.write = write;
}

void DiffusionNetwork::processBlock (float* l, float* r, int n) noexcept
{
    float wet[2][kControlInterval];
    std::copy_n (l, n, wet[0]);
    std::copy_n (r, n, wet[1]);

    const auto count = static_cast<std::uint32_t> (n);
    const auto fullyRecorded = recorded >= largestBuffer;
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t k = 0; k < static_cast<std::size_t> (kStages); ++k)
        {
            if (fullyRecorded)
                processStage<true> (stages[ch][k], readDelays[ch][k], wet[ch], n);
            else
                processStage<false> (stages[ch][k], readDelays[ch][k], wet[ch], n);
        }
    if (! fullyRecorded)
        recorded += count;

    const auto m = static_cast<float> (mix);
    for (int i = 0; i < n; ++i)
    {
        l[i] += m * (wet[0][i] - l[i]);
        r[i] += m * (wet[1][i] - r[i]);
    }
}

void DiffusionNetwork::process (float& l, float& r) noexcept
{
    if (! active)
        return;

    mix = mixTarget > mix ? std::min (mixTarget, mix + mixStep) : std::max (mixTarget, mix - mixStep);

    double unused = 0.0;
    advanceBlock (&unused, 1);
    processBlock (&l, &r, 1);

    if (mix <= 0.0 && mixTarget <= 0.0)
    {
        active = false;
        compensation = 0.0;
    }
}

} // namespace oe::dsp
