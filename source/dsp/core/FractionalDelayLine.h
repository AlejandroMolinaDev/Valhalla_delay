#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace oe::dsp
{

/** Read-only view of a delay line at a given instant.

    `limit` is the number of samples recorded since the last clear (plus the
    ones a block reader looks ahead): anything older reads as silence. That
    makes clearing a 20 s line O(1) instead of a multi-megabyte memset on the
    audio thread. Once the line has been filled the check never triggers. */
class DelayReader
{
public:
    DelayReader (const float* samples, std::uint32_t indexMask, std::uint32_t newest, std::uint32_t recorded) noexcept
        : data (samples), mask (indexMask), writeIndex (newest), limit (recorded),
          maxDelay (static_cast<double> (indexMask) - 3.0)
    {
    }

    float at (std::uint32_t delaySamples) const noexcept
    {
        return delaySamples < limit ? data[(writeIndex - delaySamples) & mask] : 0.0f;
    }

    float readLinear (double d) const noexcept
    {
        d = clampDelay (d);
        const auto di = static_cast<std::uint32_t> (d);
        const auto f = static_cast<float> (d - static_cast<double> (di));
        const auto y1 = at (di);
        const auto y2 = at (di + 1u);
        return y1 + f * (y2 - y1);
    }

    float readHermite (double d) const noexcept
    {
        d = clampDelay (d);
        if (d < 1.0)
            return readLinear (d);

        const auto di = static_cast<std::uint32_t> (d);
        const auto f = static_cast<float> (d - static_cast<double> (di));
        const auto y = four (di);

        const auto c1 = 0.5f * (y.y2 - y.y0);
        const auto c2 = y.y0 - 2.5f * y.y1 + 2.0f * y.y2 - 0.5f * y.y3;
        const auto c3 = 0.5f * (y.y3 - y.y0) + 1.5f * (y.y1 - y.y2);
        return ((c3 * f + c2) * f + c1) * f + y.y1;
    }

    float readLagrange (double d) const noexcept
    {
        d = clampDelay (d);
        if (d < 1.0)
            return readLinear (d);

        const auto di = static_cast<std::uint32_t> (d);
        const auto f = static_cast<float> (d - static_cast<double> (di));
        const auto y = four (di);

        // Lagrange basis on the nodes -1, 0, 1, 2 evaluated at f in [0, 1).
        const auto fm1 = f - 1.0f;
        const auto fm2 = f - 2.0f;
        const auto fp1 = f + 1.0f;
        return y.y0 * (-f * fm1 * fm2 * (1.0f / 6.0f))
             + y.y1 * (fp1 * fm1 * fm2 * 0.5f)
             + y.y2 * (-fp1 * f * fm2 * 0.5f)
             + y.y3 * (fp1 * f * fm1 * (1.0f / 6.0f));
    }

private:
    struct Neighbours
    {
        float y0, y1, y2, y3; // y0 = newest
    };

    Neighbours four (std::uint32_t di) const noexcept
    {
        const auto oldest = (writeIndex - di - 2u) & mask;
        if (di + 2u < limit && oldest + 3u <= mask) // recorded, and contiguous in memory (almost always)
        {
            const auto* p = data + oldest;
            return { p[3], p[2], p[1], p[0] };
        }
        return { at (di - 1u), at (di), at (di + 1u), at (di + 2u) };
    }

    double clampDelay (double d) const noexcept { return d < 0.0 ? 0.0 : (d > maxDelay ? maxDelay : d); }

    const float* data;
    std::uint32_t mask, writeIndex, limit;
    double maxDelay;
};

/** Circular delay line with fractional reads.

    - Power-of-two storage, so wrapping is a mask.
    - `push()` writes the newest sample; `reader().read*(d)` returns the signal
      delayed by d samples (d = 0 is the sample just written).
    - Interpolators: linear, 4-point 3rd-order Hermite (used for modulated reads)
      and 4-point 3rd-order Lagrange (used by the clean digital modes). Both are
      exact for integer delays, so an unmodulated echo lands exactly on its time.
    - Storage is float; the read position is double (positions reach ~4e6). */
class FractionalDelayLine
{
public:
    /** Allocates (message thread / prepareToPlay only) at least `minSamples` of storage. */
    void allocate (std::size_t minSamples)
    {
        std::size_t size = 1;
        while (size < minSamples + 4)
            size <<= 1;

        if (size != buffer.size())
        {
            std::vector<float> (size, 0.0f).swap (buffer); // also frees the old block when shrinking
            mask = static_cast<std::uint32_t> (size - 1);
        }
        clear();
    }

    /** Forgets the recorded audio. O(1), real-time safe (see DelayReader). */
    void clear() noexcept
    {
        writeIndex = 0;
        recorded = 0;
    }

    std::size_t size() const noexcept { return buffer.size(); }

    /** Largest delay (in samples) that can be read with the 4-point interpolators. */
    double maxDelay() const noexcept { return static_cast<double> (buffer.size()) - 4.0; }

    void push (float x) noexcept
    {
        writeIndex = (writeIndex + 1u) & mask;
        buffer[writeIndex] = x;
        if (recorded <= mask)
            ++recorded;
    }

    /** Appends n consecutive samples (n <= size). */
    void pushBlock (const float* x, int n) noexcept
    {
        const auto count = static_cast<std::uint32_t> (n);
        const auto start = (writeIndex + 1u) & mask;
        const auto first = std::min (count, mask + 1u - start);
        std::copy_n (x, first, buffer.data() + start);
        std::copy_n (x + first, count - first, buffer.data());
        writeIndex = (writeIndex + count) & mask;
        recorded = std::min (recorded + count, mask + 1u);
    }

    /** View of the line as it will be after `ahead` more samples have been
        pushed. The caller must not read samples that are not written yet, i.e.
        the integer part of the delay must be > ahead. */
    DelayReader reader (std::uint32_t ahead = 0) const noexcept
    {
        return { buffer.data(), mask, writeIndex + ahead, recorded + ahead };
    }

private:
    std::vector<float> buffer = std::vector<float> (8, 0.0f);
    std::uint32_t mask = 7;
    std::uint32_t writeIndex = 0;
    std::uint32_t recorded = 0;
};

} // namespace oe::dsp
