#pragma once

#include <array>

#include "dsp/Types.h"
#include "dsp/TapPlan.h"

namespace oe::dsp
{

/** Delay-time inputs resolved by the engine (sync already applied), in samples. */
struct StyleParams
{
    double delayL = 0.0;      // "Delay" / "Delay L"
    double delayR = 0.0;      // "Delay R" (Dual, PingPong)
    double spread = 0.0;      // Single
    double ratio = 0.618;     // Ratio
    double spacing = 0.0;     // Quad
    std::array<bool, 4> taps { true, true, true, true };
    QuadFeedback quadFeedback = QuadFeedback::Repeat;
};

/** L/R topology: which heads are read, how the input and the feedback are
    routed into the two delay lines, and how the heads form the wet output. */
class IStyle
{
public:
    /** Head outputs of consecutive samples, one row per sample. */
    using HeadRow = std::array<float, kMaxTaps>;

    virtual ~IStyle() = default;

    virtual Style id() const noexcept = 0;

    /** Control rate: computes the read heads for the given times. */
    virtual void plan (const StyleParams& p, TapPlan& out) noexcept = 0;

    /** Signal written into the left/right delay line before the mode chain,
        from the (driven) input and the head outputs of the previous sample:
        `previous[i]` holds the heads of the sample before i. rec* may alias in*. */
    virtual void recordBlock (const float* inL, const float* inR, const HeadRow* previous, const float* feedback,
                              float* recL, float* recR, int n) const noexcept = 0;

    /** Wet output from the head outputs. */
    virtual void wetBlock (const HeadRow* heads, float* wetL, float* wetR, int n) const noexcept = 0;
};

/** Implements the block loops of a Style from its two per-sample equations
    (`record` and `wet`), which are inlined into them. */
template <typename Derived>
class StyleBase : public IStyle
{
public:
    void recordBlock (const float* inL, const float* inR, const HeadRow* previous, const float* feedback,
                      float* recL, float* recR, int n) const noexcept final
    {
        const auto& self = static_cast<const Derived&> (*this);
        for (int i = 0; i < n; ++i)
        {
            float l = 0.0f, r = 0.0f;
            self.record (inL[i], inR[i], previous[i].data(), feedback[i], l, r);
            recL[i] = l;
            recR[i] = r;
        }
    }

    void wetBlock (const HeadRow* heads, float* wetL, float* wetR, int n) const noexcept final
    {
        const auto& self = static_cast<const Derived&> (*this);
        for (int i = 0; i < n; ++i)
            self.wet (heads[i].data(), wetL[i], wetR[i]);
    }
};

} // namespace oe::dsp
