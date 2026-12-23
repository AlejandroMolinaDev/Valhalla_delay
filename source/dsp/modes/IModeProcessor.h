#pragma once

#include <array>

#include "dsp/TapPlan.h"
#include "dsp/Types.h"
#include "dsp/core/FractionalDelayLine.h"

namespace oe::dsp
{

/** Control-rate snapshot handed to the active mode (every kControlInterval samples). */
struct ModeContext
{
    double sampleRate = 48000.0;
    Era era = Era::Present;
    float age = 0.2f;
    float pitchMix = 0.5f;
    float res = 0.3f;
    float wow = 0.25f;
    float flutter = 0.15f;
    float modRateHz = 0.5f;
    float modDepth = 0.1f;
    float freqShiftHz = 5.0f;
    float freqDetuneHz = 1.0f;
    float pitchShiftSt = 12.0f;
    float pitchDetuneCents = 10.0f;
    float driveDb = 0.0f;
    float diffAmount = 0.0f;
    double mainDelaySamples = 0.0;  // smoothed main delay (tape speed / BBD clock tracking)
};

/** Request for up to kControlInterval samples of every read head. */
struct ReadBlock
{
    using HeadRow = std::array<float, kMaxTaps>;

    const std::array<FractionalDelayLine, 2>* lines = nullptr;
    const TapPlan* plan = nullptr;
    int n = 0;
    double maxReadDelay = 0.0;
    double loopEqDelay = 0.0;                                  // group delay of the loop EQ (0 when out of the loop)
    double tapDelay[kMaxTaps][kControlInterval];               // gliding delay of each head, samples
    double diffusionDelay[kControlInterval];                   // centroid compensation of the Diffusion section
    HeadRow* heads = nullptr;                                  // output, one row per sample
};

/** Common interface of the 17 algorithms.

    Each mode contributes three things to the engine:
      - a read side: how a tap is read from the delay line (modulation,
        interpolation, grain pitch shifting, reverse playback) and an optional
        per-tap post-read stage (compander expanders, noise-reduction decode);
      - a record side, inside the feedback loop: saturation / drive, Age
        artefacts, era filters, frequency shifter, phaser, bit reduction...;
      - optional out-of-loop wet processing.

    prepare() may allocate; everything else is real-time safe. */
class IModeProcessor
{
public:
    virtual ~IModeProcessor() = default;

    virtual Mode id() const noexcept = 0;
    virtual void prepare (double sampleRate) = 0;
    virtual void reset() noexcept = 0;
    virtual void update (const ModeContext& ctx) noexcept = 0;

    // ---- Read side -------------------------------------------------------

    /** Advances the modulation sources by one sample. */
    virtual void advanceModulation() noexcept {}

    /** Modulation offset (samples) for one tap whose nominal delay is tapDelay. */
    virtual double modulationSamples (const TapLayout&, double /*tapDelay*/) noexcept { return 0.0; }

    virtual float readTap (const DelayReader& line, double delaySamples, int /*tap*/) noexcept
    {
        return line.readHermite (delaySamples);
    }

    /** Playback stage applied to the head outputs of one sample. */
    virtual void postRead (float* /*heads*/, int /*numHeads*/) noexcept {}

    /** Advances the modulation and reads every head for b.n samples in one
        call; same result as the per-sample methods above. Only valid when
        canReadBlock() says so. Implemented with runReadBlock (BlockReader.h). */
    virtual void readBlock (ReadBlock& b) noexcept = 0;

    /** Whether the next n samples can be read before any of them is recorded.
        `shortest[t]` is a lower bound of (head delay - filter compensation) and
        `shortestDelay` of the head delays themselves. */
    virtual bool canReadBlock (const double* shortest, double shortestDelay, int numTaps, int n) const noexcept
    {
        const auto excursion = maxExcursion (shortestDelay);
        for (int t = 0; t < numTaps; ++t)
            if (shortest[t] - excursion < static_cast<double> (n + 2))
                return false;
        return true;
    }

    // ---- Record side -----------------------------------------------------

    /** Record path, inside the loop (input + feedback -> this -> delay line),
        in place. n <= kControlInterval; called with n = 1 on short delays. */
    virtual void processRecordBlock (float* l, float* r, int n) noexcept = 0;

    /** Inertia of the delay-time changes ("motor"), seconds. */
    virtual double glideSeconds() const noexcept { return 0.12; }

    /** Digital modes may crossfade instead of gliding (internal option). */
    virtual bool isDigital() const noexcept { return false; }

    /** Crystal moves Low/High Cut out of the loop. */
    virtual bool loopEqInLoop() const noexcept { return true; }

    /** Average extra delay introduced by a grain/reverse reader, subtracted
        from the echo time so the echoes stay on time (zero added latency). */
    virtual double readOffsetSamples (double /*tapDelay*/) const noexcept { return 0.0; }

    /** DC group delay (samples) of the mode's in-loop filters; the engine reads
        that much earlier so every repeat stays on the delay grid. */
    virtual double recordGroupDelaySamples() const noexcept { return 0.0; }

    /** Effective converter bits (Digital / Crystal / Pitch*), -1 if not applicable. */
    virtual int quantizerBits() const noexcept { return -1; }

protected:
    /** Largest amount by which the read point can move closer to the write head
        than the nominal delay (modulation, grain window). */
    virtual double maxExcursion (double tapDelay) const noexcept { return 0.45 * tapDelay + 1.0; }
};

} // namespace oe::dsp
