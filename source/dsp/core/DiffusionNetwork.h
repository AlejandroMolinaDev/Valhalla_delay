#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "dsp/Types.h"
#include "dsp/core/RandomLfo.h"

namespace oe::dsp
{

/** Diffusion: eight series Schroeder all-passes per channel inside the loop,
    each lightly modulated so the result never sounds metallic.

    - Amount sets the all-pass gain g (0 % disables the network completely:
      it is skipped, saving CPU). ~68 % gives equal attack and decay (a bell
      shaped echo), ~91 % a dense reverb even with Feedback at 0 %.
    - Size scales the total dispersion time relative to the delay length
      (Σd = (0.01 + 0.99·size²) × reference delay, at most 20 s).
    - The energy centroid of a Schroeder all-pass is exactly its delay d,
      whatever g, so the centroid of the chain is Σd. The engine reads the
      heads Σd earlier: diffused echoes stay centred on the delay grid, and the
      transition from "off" to "barely on" (a pure delay of Σd) is seamless.
    - Switching on/off crossfades between the dry path and the network
      (30 ms); the reported compensation follows the crossfade. */
class DiffusionNetwork
{
public:
    static constexpr int kStages = 8;
    static constexpr int kModDecimation = 16;

    /** Allocates up to `maxSeconds` of total dispersion per channel. */
    void prepare (double sampleRate, double maxSeconds = 20.2);
    void reset() noexcept;

    /** Forgets the recorded audio only (parameters and modulation go on).
        O(1), real-time safe: see Stage::buffer. */
    void clearBuffers() noexcept { recorded = 0; }

    /** Control rate. referenceDelay in samples (shortest head delay). */
    void setParameters (float amount01, float size01, double referenceDelay, bool snap) noexcept;

    /** True while the network contributes (amount > 0 or still fading out). */
    bool isActive() const noexcept { return active; }

    /** Processes one sample in place (any state, including the on/off crossfade). */
    void process (float& l, float& r) noexcept;

    /** False while the on/off crossfade runs or the network is about to switch
        itself off (also right after a snap to 0 %): it must then be processed
        sample by sample, because the compensation follows the crossfade. */
    bool isSteady() const noexcept { return ! active || (mixTarget > 0.0 && identical (mix, mixTarget)); }

    /** Processes n <= kControlInterval samples in place, in two steps:
        `advanceBlock` moves the (audio-independent) stage delays and writes the
        centroid compensation of every sample, `processBlock` runs the audio. */
    void advanceBlock (double* compensationOut, int n) noexcept;
    void processBlock (float* l, float* r, int n) noexcept;

    /** Current centroid compensation (samples) for the read heads. */
    double compensationSamples() const noexcept { return compensation; }

    /** Upper bound of the compensation until the parameters change. */
    double maxCompensationSamples() const noexcept
    {
        double sum = 0.0;
        for (const auto& s : stages[0])
            sum += std::max (s.delay, s.target);
        return sum;
    }

    /** Allpass gain for a given Amount (exposed for tests / docs). */
    static double gainForAmount (double amount01) noexcept;

    /** Number of processed samples (test hook: proves the network is skipped at 0 %). */
    std::uint64_t getProcessCount() const noexcept { return processCount; }

private:
    struct Stage
    {
        // Exact size, no power-of-two padding. Samples older than `recorded`
        // read as silence, so clearing never touches the memory.
        std::vector<float> buffer;
        std::uint32_t write = 0;
        double delay = 1.0, target = 1.0, maxDelay = 1.0;
        RandomLfo lfo { 1u };
        double modDepth = 0.0;
        RandomLfo::Cache lfoCache;
        double modNow = 0.0, modStep = 0.0; // modulation evaluated every kModDecimation samples
    };

    void tickModulation() noexcept;

    template <bool FullyRecorded>
    void processStage (Stage& s, const double* readDelay, float* x, int n) noexcept;

    double fs = 48000.0;
    std::array<std::array<Stage, kStages>, 2> stages;
    double g = 0.0, gTarget = 0.0, gCoeff = 0.0, delayCoeff = 0.0;
    double mix = 0.0, mixTarget = 0.0, mixStep = 0.0;
    double totalDelay = 0.0;
    double compensation = 0.0;
    bool active = false;
    std::uint64_t processCount = 0;
    std::uint32_t recorded = 0; // samples written since the last clear (saturates at largestBuffer)
    std::uint32_t largestBuffer = 0;
    int samplesToTick = 0;      // until the next modulation update

    // Block scratch, written by advanceBlock and used by processBlock.
    double readDelays[2][kStages][kControlInterval] {};
    float gains[kControlInterval] {};
};

} // namespace oe::dsp
