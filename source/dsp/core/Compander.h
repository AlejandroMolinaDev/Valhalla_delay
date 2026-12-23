#pragma once

#include <cmath>

#include "dsp/core/Simd.h"

namespace oe::dsp
{

/** Stereo peak-ish envelope follower with separate attack / release (double state). */
class EnvelopeFollower
{
public:
    void setup (double sampleRate, double attackMs, double releaseMs) noexcept
    {
        attack = 1.0 - std::exp (-1.0 / (attackMs * 0.001 * sampleRate));
        release = 1.0 - std::exp (-1.0 / (releaseMs * 0.001 * sampleRate));
    }

    void reset() noexcept { env = Double2 (0.0); }

    Double2 process (Float2 x) noexcept
    {
        const auto a = toDouble (abs (x));
        env += select (a > env, Double2 (attack), Double2 (release)) * (a - env);
        return env;
    }

private:
    double attack = 0.1, release = 0.01;
    Double2 env {};
};

/** Compander pair as used around BBD chips (NE570-style) and tape noise
    reduction: a 2:1 compressor on the record side and a 1:2 expander on the
    playback side. Each side has its own envelope detector, so the two never
    track perfectly — the source of the characteristic "breathing", of the
    noise that follows the signal dynamics and of the ducking at high drive.
    Both process two independent channels (or heads) in parallel. */
class Compressor2to1
{
public:
    void setup (double sampleRate, double attackMs, double releaseMs, float referenceLevel) noexcept
    {
        env.setup (sampleRate, attackMs, releaseMs);
        ref = static_cast<double> (referenceLevel);
    }

    void reset() noexcept { env.reset(); }

    /** Returns the compressed samples; output level ~ sqrt(level * ref). */
    Float2 process (Float2 x) noexcept
    {
        const auto e = atLeast (env.process (x), Double2 (1.0e-4));
        const auto g = clamp (sqrt (Double2 (ref) / e), Double2 (0.1), Double2 (10.0));
        return toFloat (toDouble (x) * g);
    }

private:
    EnvelopeFollower env;
    double ref = 0.1;
};

class Expander1to2
{
public:
    void setup (double sampleRate, double attackMs, double releaseMs, float referenceLevel) noexcept
    {
        env.setup (sampleRate, attackMs, releaseMs);
        ref = static_cast<double> (referenceLevel);
    }

    void reset() noexcept { env.reset(); }

    /** Returns the expanded samples; restores level = compressed^2 / ref. */
    Float2 process (Float2 x) noexcept
    {
        const auto e = atLeast (env.process (x), Double2 (1.0e-5));
        const auto g = clamp (e / Double2 (ref), Double2 (0.001), Double2 (4.0));
        return toFloat (toDouble (x) * g);
    }

private:
    EnvelopeFollower env;
    double ref = 0.1;
};

} // namespace oe::dsp
