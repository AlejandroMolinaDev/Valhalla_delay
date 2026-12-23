#pragma once

#include <array>

#include "dsp/core/Compander.h"
#include "dsp/core/Filters.h"
#include "dsp/core/Random.h"
#include "dsp/core/Saturation.h"
#include "dsp/core/TapeTransport.h"
#include "dsp/modes/BlockReader.h"
#include "dsp/modes/IModeProcessor.h"

namespace oe::dsp
{

/** The four tape algorithms share one implementation with a variant table:

    | Variant    | Transport         | EQ                        | Noise (Age)          | Extras            |
    |------------|-------------------|---------------------------|----------------------|-------------------|
    | Tape       | delay-linked w/f  | follows delay time        | asperity + splices   |                   |
    | Tape Clean | delay-linked w/f  | follows delay, brighter   | light asperity       | finer saturation  |
    | Reel HiFi  | free (Mod R/D)    | full band, fixed          | asperity             |                   |
    | Tape NR    | delay-linked w/f  | follows delay, brightest  | very light           | 2:1 / 1:2 NR loop |

    Record chain: (NR encode) -> pre-emphasis -> tape saturation with soft
    hysteresis -> de-emphasis -> gap-loss low-pass (cutoff tracks the tape
    speed, i.e. 1/delay) -> head bump -> signal-modulated asperity noise ->
    splice. Playback: modulated read (wow / flutter) -> (NR decode). */
class TapeMode : public IModeProcessor
{
public:
    explicit TapeMode (Mode variant) noexcept;

    Mode id() const noexcept override { return variant; }
    void prepare (double sampleRate) override;
    void reset() noexcept override;
    void update (const ModeContext& ctx) noexcept override;

    static constexpr bool kModulated = true;
    void advanceModulation() noexcept final
    {
        transport.advance();
        spliceHistory[static_cast<std::size_t> (spliceIndex)] = transport.getSplice();
        spliceIndex += spliceStep;
    }
    double variation (const TapLayout& t) noexcept { return transport.speedVariation (t); }
    double offsetFor (double v, const TapLayout& t, double tapDelay) const noexcept { return TapeTransport::readOffset (v, t, tapDelay); }
    double modulationSamples (const TapLayout& t, double tapDelay) noexcept final { return offsetFor (variation (t), t, tapDelay); }

    float readTap (const DelayReader& line, double d, int) noexcept final { return line.readHermite (d); }
    void postRead (float* heads, int numHeads) noexcept final;
    void readBlock (ReadBlock& b) noexcept final;

    void processRecordBlock (float* l, float* r, int n) noexcept final;

    double readOffsetSamples (double) const noexcept final { return 0.0; }
    double glideSeconds() const noexcept override { return variant == Mode::ReelHiFi ? 0.20 : 0.35; }
    double recordGroupDelaySamples() const noexcept final { return groupDelay; }

private:
    enum class Curve
    {
        Tape,    // asymmetric soft curve (even harmonics), progressive
        TapeHot, // lower knee and stronger compression (Past era)
        Clean    // very soft, high threshold (Reel HiFi, Future era)
    };

    Mode variant;
    double fs = 48000.0;
    TapeTransport transport;

    // Per-variant constants
    double hfBase = 7500.0;    // gap-loss cutoff at the reference speed (150 ms)
    bool tracksSpeed = true;
    float noiseScale = 1.0f;
    bool hasSplices = false;
    bool noiseReduction = false;
    TapeShaper shaper { 0.12f };
    TapeShaper hotShaper { 0.2f };

    // Current state
    Curve curve = Curve::Tape;
    float inputScale = 1.0f;
    float noiseAmount = 0.0f;
    float hystUp = 1.0f, hystDown = 1.0f;
    double groupDelay = 0.0;
    double lastHf = -1.0, lastQ = -1.0, lastBump = -1.0;
    float bumpGain = 0.0f;
    float chainGain = 1.0f;

    StereoOnePole preEmph, deEmph, noiseHp;
    StereoSvf gapLoss, headBump;
    EnvelopeFollower env;
    std::array<FastRandom, 2> rng;
    Float2 magnet {};
    Compressor2to1 nrEncode;
    std::array<Expander1to2, kMaxTaps / 2> nrDecode; // one per pair of heads

    // The record path of sample i uses the splice state left by sample i - 1.
    // In block mode the heads (and the transport) run first, so the states are
    // kept: spliceHistory[i] = state seen by the record path of sample i.
    std::array<TapeTransport::Splice, kControlInterval + 1> spliceHistory {};
    int spliceIndex = 0, spliceStep = 0;
};

} // namespace oe::dsp
