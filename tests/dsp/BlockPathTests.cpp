// The block path of the engine must give the same bits as the sample-by-sample
// path (the reference), and the O(1) clears must never let old audio back.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

#include "TestHelpers.h"
#include "dsp/core/FractionalDelayLine.h"
#include "dsp/core/Smoothers.h"

using namespace oe;

namespace
{
    constexpr double kFs = 48000.0;

    /** Two engines fed identically: `block` as shipped, `reference` sample by sample.
        Preparing is slow (20 s lines), so a pair is reused after reset(). */
    struct Pair
    {
        dsp::DelayEngine block, reference;
        dsp::FastRandom noise { 99 };
        std::vector<int> blockSizes { 512 };
        std::size_t sizeIndex = 0;
        std::uint64_t position = 0;

        Pair()
        {
            block.prepare (kFs);
            reference.prepare (kFs);
            reference.setBlockProcessingEnabled (false);
        }

        void set (const dsp::EngineParams& p)
        {
            block.setParameters (p);
            reference.setParameters (p);
        }

        void reset()
        {
            block.reset();
            reference.reset();
        }

        void bypass (bool b)
        {
            block.setBypassed (b);
            reference.setBypassed (b);
        }

        /** Renders noise bursts through both; false at the first differing bit. */
        bool run (std::size_t numSamples)
        {
            test::Stereo a (numSamples);
            for (std::size_t i = 0; i < numSamples; ++i, ++position)
            {
                const auto gate = (position / 1500) % 3 == 2 ? 0.0f : 0.4f; // pauses: tails and ducker release
                a.l[i] = gate * noise.nextBipolar();
                a.r[i] = gate * noise.nextBipolar();
            }
            auto b = a;

            dsp::ScopedFlushDenormals ftz;
            for (std::size_t pos = 0; pos < numSamples;)
            {
                const auto want = static_cast<std::size_t> (blockSizes[sizeIndex++ % blockSizes.size()]);
                const auto n = std::min (want, numSamples - pos);
                block.process (a.l.data() + pos, a.r.data() + pos, static_cast<int> (n));
                reference.process (b.l.data() + pos, b.r.data() + pos, static_cast<int> (n));
                pos += n;
            }

            for (std::size_t i = 0; i < numSamples; ++i)
                if (std::bit_cast<std::uint32_t> (a.l[i]) != std::bit_cast<std::uint32_t> (b.l[i])
                    || std::bit_cast<std::uint32_t> (a.r[i]) != std::bit_cast<std::uint32_t> (b.r[i]))
                {
                    UNSCOPED_INFO ("first difference at sample " << i << " of this run: " << a.l[i] << "/" << a.r[i]
                                                                 << " vs " << b.l[i] << "/" << b.r[i]);
                    return false;
                }
            return true;
        }
    };

    dsp::EngineParams busyParams (dsp::Mode mode, dsp::Style style, float diffusion)
    {
        dsp::EngineParams p;
        p.mode = mode;
        p.style = style;
        p.syncL = p.syncR = dsp::kSyncFree;
        p.feedback = 0.75f;
        p.mix = 0.7f;
        p.width = 0.6f;
        p.age = 0.4f;
        p.driveDb = 6.0f;
        p.duck = 0.4f;
        p.modDepth = 0.5f;
        p.modRateHz = 3.0f;
        p.diffAmount = diffusion;
        p.diffSize = 0.3f;
        p.spreadMs = 2.0f;
        p.quadFeedback = dsp::QuadFeedback::Swell;
        return p;
    }

    void setDelay (dsp::EngineParams& p, float ms)
    {
        p.delayLMs = ms;
        p.delayRMs = ms * 1.37f;
    }

    bool isSilent (const test::Stereo& s)
    {
        const auto zero = [] (float x) { return x == 0.0f; };
        return std::all_of (s.l.begin(), s.l.end(), zero) && std::all_of (s.r.begin(), s.r.end(), zero);
    }
} // namespace

TEST_CASE ("Block path: bit-identical for every mode x style, diffusion off and on", "[blockpath]")
{
    Pair pair;
    pair.blockSizes = { 512, 31, 97 };
    // Very short delays (sample path), around the switch-over, then gliding up and down.
    const float delays[] { 1.0f, 2.5f, 9.0f, 40.0f, 400.0f, 4.0f };

    for (int m = 0; m < dsp::kNumModes; ++m)
        for (int s = 0; s < dsp::kNumStyles; ++s)
            for (const float diffusion : { 0.0f, 0.6f })
            {
                auto p = busyParams (static_cast<dsp::Mode> (m), static_cast<dsp::Style> (s), diffusion);
                p.era = static_cast<dsp::Era> ((m + s) % dsp::kNumEras);
                INFO (dsp::kModeNames[static_cast<std::size_t> (m)] << " / " << dsp::kStyleNames[static_cast<std::size_t> (s)]
                                                                    << " / diffusion " << diffusion);
                setDelay (p, delays[0]);
                pair.set (p);
                pair.reset();
                for (const float ms : delays)
                {
                    INFO ("delay " << ms << " ms");
                    setDelay (p, ms);
                    pair.set (p);
                    REQUIRE (pair.run (2600));
                }
            }
}

TEST_CASE ("Block path: bit-identical on steady delays from 1 to 400 ms", "[blockpath]")
{
    Pair pair;
    pair.blockSizes = { 256, 1, 63 };
    for (int m = 0; m < dsp::kNumModes; ++m)
    {
        // Snapped (not glided) delays: each engine sits on one side of the switch-over.
        const float delays[] { 1.0f, 1.7f, 3.3f, 7.0f, 15.0f, 33.0f, 120.0f, 400.0f };
        const float ms = delays[m % 8];
        for (const float delay : { ms, 400.0f })
        {
            auto p = busyParams (static_cast<dsp::Mode> (m), dsp::Style::Dual, m % 2 == 0 ? 0.0f : 0.4f);
            setDelay (p, delay);
            pair.set (p);
            pair.reset();
            INFO (dsp::kModeNames[static_cast<std::size_t> (m)] << " at " << delay << " ms");
            REQUIRE (pair.run (static_cast<std::size_t> (delay * 0.001f * static_cast<float> (kFs)) + 6000));
        }
    }
}

TEST_CASE ("Block path: bit-identical under automation with odd host block sizes", "[blockpath]")
{
    Pair pair;
    pair.blockSizes = { 1, 7, 33, 64, 127, 511, 3, 1024, 29, 5 };

    for (const std::uint32_t seed : { 11u, 22u, 33u, 44u })
    {
        dsp::FastRandom rng (seed);
        const auto unit = [&rng] { return 0.5f + 0.5f * rng.nextBipolar(); };
        const auto pick = [&unit] (int count) { return std::min (count - 1, static_cast<int> (unit() * static_cast<float> (count))); };

        auto p = busyParams (dsp::Mode::Tape, dsp::Style::Single, 0.0f);
        pair.bypass (false);
        pair.set (p);
        pair.reset();
        bool bypassed = false;

        for (int step = 0; step < 90; ++step)
        {
            switch (pick (9))
            {
                case 0: setDelay (p, std::exp (unit() * std::log (400.0f))); break; // 1..400 ms, log-uniform
                case 1: p.mode = static_cast<dsp::Mode> (pick (dsp::kNumModes)); break;
                case 2: p.style = static_cast<dsp::Style> (pick (dsp::kNumStyles)); break;
                case 3: p.era = static_cast<dsp::Era> (pick (dsp::kNumEras)); break;
                case 4:
                    p.feedback = 1.5f * unit();
                    p.mix = unit();
                    p.width = rng.nextBipolar();
                    p.driveDb = 24.0f * unit();
                    break;
                case 5:
                    p.diffAmount = pick (3) == 0 ? 0.0f : unit();
                    p.diffSize = unit();
                    break;
                case 6:
                    p.lowCutHz = 10.0f + 500.0f * unit();
                    p.highCutHz = 1000.0f + 15000.0f * unit();
                    p.age = unit();
                    p.duck = unit();
                    p.modDepth = unit();
                    p.wow = unit();
                    p.pitchShiftSt = 12.0f * rng.nextBipolar();
                    break;
                case 7:
                    p.spacing = unit();
                    p.ratio = 0.05f + 0.95f * unit();
                    p.taps = { pick (2) == 0, pick (2) == 0, pick (2) == 0, true };
                    p.digitalTimeCrossfade = pick (3) == 0;
                    break;
                default: bypassed = ! bypassed; break;
            }
            pair.set (p);
            pair.bypass (bypassed);
            INFO ("seed " << seed << ", step " << step << ", mode " << static_cast<int> (p.mode) << ", style "
                          << static_cast<int> (p.style) << ", delay " << p.delayLMs);
            // Long enough sometimes to complete a bypass (30 ms) or a mode crossfade.
            REQUIRE (pair.run (static_cast<std::size_t> (200 + pick (3000))));
        }
    }
}

// Minimal form of a failure the automation test found: after a snap (reset or
// bypass release) with Diffusion at 0 %, the network must switch itself off on
// both paths, otherwise it records audio that comes back when it is re-enabled.
TEST_CASE ("Block path: Diffusion turned off across a reset, then on again", "[blockpath][diffusion]")
{
    Pair pair;
    auto p = busyParams (dsp::Mode::Digital, dsp::Style::Single, 0.5f);
    setDelay (p, 100.0f);
    pair.set (p);
    REQUIRE (pair.run (4000));

    p.diffAmount = 0.0f;
    pair.set (p);
    pair.reset();
    REQUIRE (pair.run (4000));
    CHECK (pair.block.getDiffusionProcessCount() == pair.reference.getDiffusionProcessCount());

    p.diffAmount = 0.5f;
    pair.set (p);
    REQUIRE (pair.run (8000));
}

TEST_CASE ("Block path: time crossfade option switched off while a crossfade runs", "[blockpath]")
{
    Pair pair;
    auto p = busyParams (dsp::Mode::Digital, dsp::Style::Single, 0.0f);
    p.digitalTimeCrossfade = true;
    setDelay (p, 200.0f);
    pair.set (p);
    REQUIRE (pair.run (12000));

    setDelay (p, 65.0f);
    pair.set (p);
    REQUIRE (pair.run (1000)); // the 40 ms crossfade is half way

    p.digitalTimeCrossfade = false;
    pair.set (p);
    REQUIRE (pair.run (2000));
}

TEST_CASE ("No stale audio after reset() or after a bypass", "[blockpath][stale]")
{
    dsp::DelayEngine e;
    e.prepare (kFs);
    const auto fill = [&e]
    {
        auto noise = test::whiteNoise (test::samplesFor (0.8, kFs), 0.5f);
        test::render (e, noise, { 256 });
        return ! isSilent (noise);
    };
    const auto silence = [&e]
    {
        test::Stereo s (test::samplesFor (0.9, kFs));
        test::render (e, s, { 256 });
        return isSilent (s);
    };

    for (int m = 0; m < dsp::kNumModes; ++m)
    {
        INFO (dsp::kModeNames[static_cast<std::size_t> (m)]);
        auto p = busyParams (static_cast<dsp::Mode> (m), dsp::Style::Dual, 0.7f);
        p.diffSize = 0.8f;
        p.age = 0.0f; // Age adds its own hiss
        p.mix = 1.0f; // wet only
        setDelay (p, 300.0f);
        e.setParameters (p);

        REQUIRE (fill());
        e.reset();
        REQUIRE (silence());

        REQUIRE (fill());
        e.setBypassed (true);
        test::Stereo s (test::samplesFor (0.1, kFs));
        test::render (e, s, { 256 });
        e.setBypassed (false);
        REQUIRE (silence());
    }
}

TEST_CASE ("Delay line: nothing is readable until recorded after clear()", "[delayline]")
{
    dsp::FractionalDelayLine line;
    line.allocate (60);
    for (std::size_t i = 0; i < 3 * line.size(); ++i)
        line.push (1.0f);
    line.clear();

    const auto top = static_cast<int> (line.size()) + 2;
    for (std::uint32_t recorded = 0; recorded < 6; ++recorded)
    {
        const auto r = line.reader();
        for (int d = 0; d < 4 * top; ++d)
        {
            const auto delay = 0.25 * d;
            INFO ("recorded " << recorded << ", delay " << delay);
            if (static_cast<std::uint32_t> (delay) >= recorded)
            {
                REQUIRE (r.at (static_cast<std::uint32_t> (delay)) == 0.0f);
                REQUIRE (r.readLinear (delay) == 0.0f);
            }
            if (static_cast<std::uint32_t> (delay) >= recorded + 1u) // the 4-point readers look one sample newer
            {
                REQUIRE (r.readHermite (delay) == 0.0f);
                REQUIRE (r.readLagrange (delay) == 0.0f);
            }
        }
        line.push (1.0f);
    }
}

TEST_CASE ("Delay line: pushBlock equals single pushes, reader(ahead) equals the later reader", "[delayline]")
{
    dsp::FractionalDelayLine single, blocked;
    single.allocate (60);
    blocked.allocate (60);
    const auto size = static_cast<int> (single.size());
    dsp::FastRandom rng (8);
    std::vector<float> data (single.size());

    const auto equal = [size] (const dsp::DelayReader& a, const dsp::DelayReader& b, int from)
    {
        for (int d = from * 4; d < size * 4 + 8; ++d)
        {
            const auto delay = 0.25 * d + 0.01;
            const auto di = static_cast<std::uint32_t> (std::min (delay, static_cast<double> (size) - 4.0));
            if (a.at (di) != b.at (di) || a.readLinear (delay) != b.readLinear (delay)
                || a.readHermite (delay) != b.readHermite (delay) || a.readLagrange (delay) != b.readLagrange (delay))
                return false;
        }
        return true;
    };

    for (int round = 0; round < 400; ++round)
    {
        const auto n = round % 37 == 0 ? size : 1 + round % 33; // includes a full-size block
        for (int i = 0; i < n; ++i)
            data[static_cast<std::size_t> (i)] = rng.nextBipolar();
        INFO ("round " << round << ", n " << n);

        // Looking ahead before the block is written: only delays older than the block are valid.
        const auto ahead = static_cast<std::uint32_t> (std::min (n, 32));
        const auto early = blocked.reader (ahead);
        std::vector<float> seen;
        for (auto d = ahead + 1u; d + 4u < static_cast<std::uint32_t> (size); ++d)
        {
            seen.push_back (early.readHermite (d + 0.3));
            seen.push_back (early.readLagrange (d + 0.7));
            seen.push_back (early.readLinear (d + 0.5));
        }

        for (int i = 0; i < n; ++i)
            single.push (data[static_cast<std::size_t> (i)]);
        blocked.pushBlock (data.data(), static_cast<int> (ahead)); // ahead <= n

        const auto late = blocked.reader();
        std::size_t k = 0;
        for (auto d = ahead + 1u; d + 4u < static_cast<std::uint32_t> (size); ++d)
        {
            REQUIRE (seen[k++] == late.readHermite (d + 0.3));
            REQUIRE (seen[k++] == late.readLagrange (d + 0.7));
            REQUIRE (seen[k++] == late.readLinear (d + 0.5));
        }

        if (n > static_cast<int> (ahead))
            blocked.pushBlock (data.data() + ahead, n - static_cast<int> (ahead)); // the rest of the round
        REQUIRE (equal (single.reader(), blocked.reader(), 0));

        if (round % 101 == 100)
        {
            single.clear();
            blocked.clear();
        }
    }
}

TEST_CASE ("Smoothers: fill() equals next(), lowerBound() bounds the future", "[smoothers]")
{
    dsp::FastRandom rng (4);
    const auto unit = [&rng] { return 0.5f + 0.5f * rng.nextBipolar(); };

    for (const double time : { 0.0, 0.0005, 0.02, 0.12 })
    {
        dsp::OnePoleSmoother<float> a, b;
        dsp::MotorSmoother m, n;
        a.setTime (kFs, time);
        b.setTime (kFs, time);
        m.setTime (kFs, time);
        n.setTime (kFs, time);
        a.reset (0.3f);
        b.reset (0.3f);
        m.reset (100.0);
        n.reset (100.0);

        for (int round = 0; round < 3000; ++round)
        {
            if (round % 700 == 0) // long stretches so that the fixed point is reached
            {
                const auto t = round % 1400 == 0 ? unit() : 0.0f;
                a.setTarget (t);
                b.setTarget (t);
            }
            if (round % 500 == 0 || (round < 100 && round % 7 == 0)) // also retarget mid-glide
            {
                const auto t = 4.0e6 * static_cast<double> (unit() * unit());
                m.setTarget (t);
                n.setTarget (t);
            }

            const auto count = 1 + round % 32;
            float f[32];
            double d[32];
            const auto bound = m.lowerBound();
            a.fill (f, count);
            m.fill (d, count);
            for (int i = 0; i < count; ++i)
            {
                const auto expectedF = b.next();
                const auto expectedD = n.next();
                if (f[i] != expectedF || d[i] != expectedD)
                    FAIL ("fill differs: time " << time << ", round " << round << ", index " << i);
                if (d[i] < bound - 1.0e-9 * std::max (1.0, std::abs (bound)))
                    FAIL ("lowerBound " << bound << " > later value " << d[i]);
            }
            if (m.getCurrent() != n.getCurrent())
                FAIL ("state differs after fill");
        }

        // The bound holds over the whole remaining glide, not only one block.
        m.setTarget (10.0);
        m.next();
        const auto bound = m.lowerBound();
        for (int i = 0; i < 200000; ++i)
            if (m.next() < bound - 1.0e-9)
                FAIL ("lowerBound broken after " << i << " samples");
    }
    SUCCEED();
}
