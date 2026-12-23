#pragma once

#include <array>

#include "dsp/core/FastMath.h"

namespace oe::dsp
{

/** Single-sideband frequency shifter (linear shift in Hz, not harmonic).

    A Hilbert transformer made of two parallel chains of four 2nd-order
    all-pass sections (coefficients of the classic 90° phase-difference
    network, accurate over practically the whole audio band) gives an in-phase and a
    quadrature signal; they are mixed with a double-precision quadrature
    oscillator: y = I·cos(φ) + Q·sin(φ) (upper sideband). Left and right shift by
    (shift ± detune / 2) Hz: small detunes widen the image, large ones turn
    into a fast auto-pan. */
class FrequencyShifter
{
public:
    void prepare (double sampleRate) noexcept;
    void reset() noexcept;

    void setShift (double shiftHz, double detuneHz) noexcept
    {
        increment = Double2 ((shiftHz + 0.5 * detuneHz) / fs, (shiftHz - 0.5 * detuneHz) / fs);
    }

    /** Hilbert pair of both channels for one sample. */
    struct IQ
    {
        Double2 i, q;
    };

    IQ hilbert (Double2 x) noexcept
    {
        auto a = x, b = x;
        for (std::size_t i = 0; i < pathA.size(); ++i)
        {
            a = pathA[i].process (a);
            b = pathB[i].process (b);
        }
        const auto inPhase = delayedA; // path A delayed by one sample is in phase ...
        delayedA = a;
        return { inPhase, b };         // ... path B leads it by 90°
    }

    Float2 process (Float2 input) noexcept
    {
        const auto iq = hilbert (toDouble (input));
        // With Q leading I by 90°, I·cos + Q·sin is the upper sideband (shift up for positive Hz).
        const auto y = toFloat (iq.i * sinTurns (quarterTurnAhead (phase)) + iq.q * sinTurns (phase));

        phase += increment; // |increment| < 1
        phase = select (phase < Double2 (1.0), phase, phase - Double2 (1.0));
        phase = select (phase < Double2 (0.0), phase + Double2 (1.0), phase);
        return y;
    }

    /** Group delay of the in-phase path around 1 kHz (samples), for echo-time compensation. */
    double groupDelaySamples() const noexcept { return groupDelay; }

private:
    struct Section
    {
        double a2 = 0.0;
        Double2 x1 {}, x2 {}, y1 {}, y2 {};

        Double2 process (Double2 x) noexcept
        {
            const auto y = Double2 (a2) * (x + y2) - x2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            return y;
        }
    };

    double fs = 48000.0;
    std::array<Section, 4> pathA, pathB;
    Double2 delayedA {}, phase {}, increment {};
    double groupDelay = 0.0;
};

} // namespace oe::dsp
