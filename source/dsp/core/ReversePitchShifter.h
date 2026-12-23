#pragma once

#include <algorithm>
#include <array>

#include "dsp/Types.h"
#include "dsp/core/FractionalDelayLine.h"
#include "dsp/core/GrainPitchShifter.h"

namespace oe::dsp
{

/** Reverse + pitch reader for the Pitch Reverse mode.

    Plays back segments of the delay line backwards; the splice (segment)
    length is the head's delay time. A grain starting at delay d0 moves its
    read delay as d(t) = d0 + (1 + r)·t, i.e. the read point travels backwards
    through the recorded audio at r x real time: reversal and pitch shift (r =
    pitch ratio) in one move. Two grains half a segment apart with smooth windows
    that sum to 1 crossfade every splice without clicks. The
    segment is shortened when (1 + r)·T would not fit in the 20 s buffer. */
class ReversePitchShifter
{
public:
    void prepare (double sampleRate, double maxDelaySamples) noexcept
    {
        fs = sampleRate;
        maxDelay = maxDelaySamples;
        reset();
    }

    void reset() noexcept
    {
        for (auto& h : heads)
        {
            h.phase = { 0.0, 0.5 };
            h.setSegment (0.25 * fs);
        }
    }

    void setRatios (double left, double right) noexcept { ratio = { left, right }; }

    /** Advances every head's grains by one sample. */
    void advance() noexcept
    {
        for (auto& h : heads)
            for (auto& ph : h.phase)
                ph = wrapPhase (ph + h.step); // 0 < step < 1
    }

    /** `segmentLength` = the head's delay (samples): sets the splice size. */
    float read (const DelayReader& line, double segmentLength, int tap) noexcept
    {
        auto& h = heads[static_cast<std::size_t> (tap)];
        const auto r = ratio[static_cast<std::size_t> (tap & 1)];
        h.setSegment (fit (segmentLength, r));

        float out = 0.0f;
        for (const auto p : h.phase)
            out += static_cast<float> (grainWindow (p)) * line.readHermite (kStart + (1.0 + r) * p * h.segment);
        return out;
    }

    /** Whether the next n samples of a head only read audio that is already
        recorded, i.e. no grain is (or gets) near the write head. The segment
        length must stay >= shortestSegment meanwhile. */
    bool canReadAhead (int tap, double shortestSegment, int n) const noexcept
    {
        const auto& h = heads[static_cast<std::size_t> (tap)];
        const auto r = ratio[static_cast<std::size_t> (tap & 1)];
        const auto segment = fit (shortestSegment, r);
        const auto travel = static_cast<double> (n + 2) / std::min (segment, h.segment); // upper bound of the phase travel
        for (const auto p : h.phase)
            if (p + travel >= 1.0 || (1.0 + r) * p * segment < static_cast<double> (n + 2))
                return false;
        return true;
    }

private:
    static constexpr double kStart = 2.0; // grains start just behind the write head

    double fit (double segmentLength, double r) const noexcept
    {
        return std::clamp (segmentLength, 0.01 * fs, (maxDelay - kStart) / (1.0 + r));
    }

    struct Head
    {
        std::array<double, 2> phase { 0.0, 0.5 };
        double segment = 1.0, step = 1.0;

        void setSegment (double s) noexcept
        {
            if (s != segment)
            {
                segment = s;
                step = 1.0 / s;
            }
        }
    };

    double fs = 48000.0;
    double maxDelay = 48000.0;
    std::array<double, 2> ratio { 1.0, 1.0 };
    std::array<Head, kMaxTaps> heads {};
};

} // namespace oe::dsp
