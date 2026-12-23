#include "dsp/modes/TapeMode.h"

#include <algorithm>
#include <cmath>

namespace oe::dsp
{

namespace
{
    constexpr double kReferenceDelaySeconds = 0.15; // speed factor 1 at 150 ms
    constexpr float kEmphasis = 1.0f;               // +6 dB high-frequency pre-emphasis
} // namespace

TapeMode::TapeMode (Mode v) noexcept : variant (v), transport (static_cast<std::uint32_t> (v) * 31u + 3u)
{
    rng[0].setSeed (0xA341316Cu + static_cast<std::uint32_t> (v));
    rng[1].setSeed (0xC8013EA4u + static_cast<std::uint32_t> (v));

    switch (variant)
    {
        case Mode::TapeClean: hfBase = 10000.0; noiseScale = 0.25f; shaper.setBias (0.05f); break;
        case Mode::ReelHiFi:  hfBase = 16000.0; noiseScale = 0.4f;  shaper.setBias (0.08f); tracksSpeed = false; break;
        case Mode::TapeNR:    hfBase = 11500.0; noiseScale = 0.12f; shaper.setBias (0.10f); noiseReduction = true; break;
        default:              hfBase = 7500.0;  noiseScale = 1.0f;  shaper.setBias (0.12f); hasSplices = true; break;
    }
}

void TapeMode::prepare (double sampleRate)
{
    fs = sampleRate;
    transport.prepare (fs);
    preEmph.setup (3000.0, fs);
    deEmph.setup (3000.0, fs);
    noiseHp.setup (1200.0, fs);
    env.setup (fs, 1.0, 50.0);
    nrEncode.setup (fs, 2.0, 40.0, 0.1f);
    for (auto& d : nrDecode)
        d.setup (fs, 2.5, 50.0, 0.1f);

    // Soft hysteresis: the magnetisation follows the drive faster when it
    // grows than when it relaxes (level-dependent HF compression).
    hystUp = static_cast<float> (1.0 - std::exp (-kTwoPi * 22000.0 / fs));
    hystDown = static_cast<float> (1.0 - std::exp (-kTwoPi * 14000.0 / fs));

    lastHf = lastQ = lastBump = -1.0;
    reset();
}

void TapeMode::reset() noexcept
{
    transport.reset();
    spliceHistory[0] = transport.getSplice();
    for (auto* f : { &preEmph, &deEmph, &noiseHp })
        f->reset();
    gapLoss.reset();
    headBump.reset();
    env.reset();
    nrEncode.reset();
    for (auto& d : nrDecode)
        d.reset();
    magnet = Float2 (0.0f);
}

void TapeMode::update (const ModeContext& ctx) noexcept
{
    const auto delaySec = std::max (ctx.mainDelaySamples / fs, 0.001);
    const auto speed = kReferenceDelaySeconds / delaySec; // tape speed relative to the reference

    // --- Transport ----------------------------------------------------------
    if (variant == Mode::ReelHiFi)
        transport.setFree (static_cast<double> (ctx.modRateHz), ctx.modDepth);
    else
        transport.setDelayLinked (ctx.wow, ctx.flutter, ctx.mainDelaySamples);
    transport.setSplice (hasSplices ? ctx.age : 0.0f, ctx.mainDelaySamples);

    // --- Era ------------------------------------------------------------------
    double eraHf = 1.0, eraQ = 0.707, bumpDb = 2.0;
    switch (ctx.era)
    {
        case Era::Past:
            eraHf = 0.8; eraQ = 1.1; bumpDb = 2.0;
            curve = variant == Mode::TapeClean ? Curve::Tape : Curve::TapeHot;
            inputScale = 1.15f;
            break;
        case Era::Present:
            eraHf = 1.0; eraQ = 0.85; bumpDb = 1.5;
            curve = Curve::Tape;
            inputScale = 1.0f;
            break;
        case Era::Future:
            eraHf = 1.3; eraQ = 0.707; bumpDb = 0.8;
            curve = variant == Mode::ReelHiFi ? Curve::Clean : Curve::Tape;
            inputScale = 0.8f;
            break;
    }

    // --- EQ: gap loss follows the tape speed, head bump moves with it --------
    double hf = hfBase * eraHf;
    double q = 0.707;
    double bumpHz = 50.0;
    if (tracksSpeed)
    {
        hf *= std::pow (speed, 0.6);
        // Past era: the gap-loss filter resonates more at short delays (high speed).
        q = 0.707 + (eraQ - 0.707) * std::clamp (speed / 2.0, 0.0, 1.0);
        bumpHz = std::clamp (70.0 * std::sqrt (speed), 35.0, 200.0);
    }
    else
    {
        bumpDb *= 0.6;
    }
    hf = std::clamp (hf, 2200.0, 0.45 * fs);

    if (std::abs (hf - lastHf) > 0.5 || std::abs (q - lastQ) > 1.0e-4)
    {
        gapLoss.setup (hf, q, fs);
        lastHf = hf;
        lastQ = q;
        groupDelay = lowpassGroupDelay (hf, q, fs) + onePoleGroupDelay (18000.0, fs);
    }
    if (std::abs (bumpHz - lastBump) > 0.1)
    {
        headBump.setup (bumpHz, 1.2, fs);
        lastBump = bumpHz;
    }
    bumpGain = static_cast<float> (std::pow (10.0, bumpDb / 20.0) - 1.0);

    // Normalise the chain so its most resonant frequency (head bump, gap-loss
    // peak) has unity gain: self-oscillation then starts at ~100 % Feedback in
    // every era, as on a calibrated machine; mid frequencies lose a little
    // level on each pass, which is part of the tape sound.
    const auto lpfPeak = q > 0.7072 ? q / std::sqrt (1.0 - 1.0 / (4.0 * q * q)) : 1.0;
    chainGain = static_cast<float> (1.0 / ((1.0 + static_cast<double> (bumpGain)) * lpfPeak));

    // --- Age: asperity noise ---------------------------------------------------
    noiseAmount = ctx.age * noiseScale * 0.02f;
}

void TapeMode::processRecordBlock (float* l, float* r, int n) noexcept
{
    // Local copies keep the filter states in registers during the loop.
    auto follower = env;
    auto pre = preEmph, de = deEmph;
    auto gap = gapLoss, bump = headBump;
    auto m = magnet;
    const auto splicing = transport.hasSplice();

    for (int i = 0; i < n; ++i)
    {
        Float2 x (l[i], r[i]);
        const auto e = follower.process (x);

        if (noiseReduction)
        {
            // The record amplifier saturates before the NR encoder; otherwise the
            // 2:1 encoder would hide the Drive from the tape entirely.
            x = shaper.process (x);
            x = nrEncode.process (x);
        }

        // Pre-emphasis -> saturation (+ soft hysteresis) -> de-emphasis.
        auto y = x + Float2 (kEmphasis) * toFloat (pre.highpass (toDouble (x)));
        const auto in = y * Float2 (inputScale);
        const auto driven = curve == Curve::Tape ? shaper.process (in)
                          : curve == Curve::TapeHot ? hotShaper.processHot (in)
                                                    : sat::clean (in);
        m += select (abs (driven) > abs (m), Float2 (hystUp), Float2 (hystDown)) * (driven - m);
        y = m / Float2 (inputScale);
        y -= Float2 (kEmphasis / (1.0f + kEmphasis)) * toFloat (de.highpass (toDouble (y)));

        // Gap loss + head bump.
        auto d = gap.lowpass (toDouble (y));
        d += Double2 (static_cast<double> (bumpGain)) * bump.bandpass (d);
        y = toFloat (d) * Float2 (chainGain);

        // Asperity (modulation) noise: proportional to the signal envelope.
        if (noiseAmount > 0.0f)
        {
            const Float2 white (rng[0].nextBipolar(), rng[1].nextBipolar());
            y += Float2 (noiseAmount) * toFloat (e) * toFloat (noiseHp.highpass (toDouble (white)));
        }

        if (splicing)
            y = transport.applySplice (y, e, spliceHistory[static_cast<std::size_t> (i)]);

        l[i] = y.left();
        r[i] = y.right();
    }

    env = follower;
    preEmph = pre;
    deEmph = de;
    gapLoss = gap;
    headBump = bump;
    magnet = m;
    spliceHistory[0] = transport.getSplice();
}

void TapeMode::readBlock (ReadBlock& b) noexcept
{
    spliceHistory[0] = transport.getSplice();
    spliceIndex = spliceStep = 1;
    runReadBlock (*this, b);
    spliceIndex = spliceStep = 0;
}

void TapeMode::postRead (float* heads, int numHeads) noexcept
{
    if (! noiseReduction)
        return;
    for (int h = 0; h < numHeads; h += 2)
    {
        const auto y = nrDecode[static_cast<std::size_t> (h / 2)].process (Float2 (heads[h], heads[h + 1]));
        heads[h] = y.left();
        heads[h + 1] = y.right();
    }
}

} // namespace oe::dsp
