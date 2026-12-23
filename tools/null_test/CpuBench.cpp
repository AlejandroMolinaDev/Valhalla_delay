// cpu_bench: CPU cost of DelayEngine (% of one core, 48 kHz, 256-sample blocks).
//
//   cpu_bench [--csv]
//
// Single threaded. Input is generated beforehand and not timed; every cell is the
// minimum of 5 runs of 0.5 s of audio after a 0.5 s warm-up.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

#include "dsp/DelayEngine.h"
#include "dsp/core/Denormals.h"
#include "dsp/core/Random.h"

using namespace oe;

namespace
{
    constexpr double kFs = 48000.0;
    constexpr std::size_t kBlock = 256;
    constexpr std::size_t kBlocks = 94; // about 0.5 s
    constexpr std::size_t kSamples = kBlock * kBlocks;
    constexpr int kRepeats = 5;
    constexpr std::size_t kColumns = dsp::kNumStyles + 2;

    constexpr std::array<const char*, kColumns> kColumnNames { "Single", "Dual", "Ratio", "PingPong", "Quad", "Single+Diff", "Single0ms" };

    struct Buffers
    {
        std::vector<float> l = std::vector<float> (kSamples), r = std::vector<float> (kSamples);
    };

    dsp::EngineParams benchParams (dsp::Mode mode, std::size_t column)
    {
        dsp::EngineParams p;
        p.mode = mode;
        p.style = column < static_cast<std::size_t> (dsp::kNumStyles) ? static_cast<dsp::Style> (column) : dsp::Style::Single;
        p.feedback = 0.6f;
        p.duck = 0.3f;
        p.diffAmount = column == 5 ? 0.6f : 0.0f;
        p.syncL = p.syncR = 0;
        p.delayLMs = column == 6 ? 0.0f : 330.0f;
        p.delayRMs = column == 6 ? 0.0f : 410.0f;
        return p;
    }

    /** Processes a copy of the input; returns the seconds spent inside process(). */
    double timedRun (dsp::DelayEngine& engine, const Buffers& input, Buffers& work)
    {
        std::copy (input.l.begin(), input.l.end(), work.l.begin());
        std::copy (input.r.begin(), input.r.end(), work.r.begin());
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t pos = 0; pos < kSamples; pos += kBlock)
            engine.process (work.l.data() + pos, work.r.data() + pos, static_cast<int> (kBlock));
        const auto t1 = std::chrono::steady_clock::now();
        return std::chrono::duration<double> (t1 - t0).count();
    }

    double measure (const dsp::EngineParams& p, const Buffers& input, Buffers& work)
    {
        dsp::DelayEngine engine;
        engine.prepare (kFs);
        engine.setParameters (p);
        timedRun (engine, input, work); // warm-up
        auto best = std::numeric_limits<double>::max();
        for (int i = 0; i < kRepeats; ++i)
            best = std::min (best, timedRun (engine, input, work));
        return 100.0 * best / (static_cast<double> (kSamples) / kFs);
    }

    double resetMilliseconds (double fs, const Buffers& input, Buffers& work)
    {
        dsp::DelayEngine engine;
        engine.prepare (fs);
        engine.setParameters (benchParams (dsp::Mode::Tape, 5));
        auto best = std::numeric_limits<double>::max();
        for (int i = 0; i < 9; ++i)
        {
            timedRun (engine, input, work); // dirty the buffers
            const auto t0 = std::chrono::steady_clock::now();
            engine.reset();
            const auto t1 = std::chrono::steady_clock::now();
            best = std::min (best, std::chrono::duration<double, std::milli> (t1 - t0).count());
        }
        return best;
    }
} // namespace

int main (int argc, char** argv)
{
    const bool csv = argc == 2 && std::strcmp (argv[1], "--csv") == 0;
    if (argc > 1 && ! csv)
    {
        std::printf ("usage: cpu_bench [--csv]\n");
        return 2;
    }

    dsp::ScopedFlushDenormals ftz;
    Buffers input, work;
    dsp::FastRandom rng (7);
    for (std::size_t i = 0; i < kSamples; ++i)
    {
        input.l[i] = 0.2f * rng.nextBipolar();
        input.r[i] = 0.2f * rng.nextBipolar();
    }

    if (! csv)
        std::printf ("CPU (%% of one core, 48 kHz stereo, 256-sample blocks)\n");
    std::printf (csv ? "%s" : "%-15s", "mode");
    for (const auto* name : kColumnNames)
        std::printf (csv ? ",%s" : " %11s", name);
    std::printf (csv ? ",%s\n" : " %11s\n", "mean");

    const auto printRow = [csv] (const char* label, const std::array<double, kColumns>& row)
    {
        std::printf (csv ? "%s" : "%-15s", label);
        double sum = 0.0;
        for (const auto v : row)
        {
            std::printf (csv ? ",%.4f" : " %11.3f", v);
            sum += v;
        }
        const auto mean = sum / static_cast<double> (kColumns);
        std::printf (csv ? ",%.4f\n" : " %11.3f\n", mean);
        std::fflush (stdout);
    };

    std::array<double, kColumns> columnMean {};
    for (std::size_t m = 0; m < static_cast<std::size_t> (dsp::kNumModes); ++m)
    {
        std::array<double, kColumns> row {};
        for (std::size_t c = 0; c < kColumns; ++c)
        {
            row[c] = measure (benchParams (static_cast<dsp::Mode> (m), c), input, work);
            columnMean[c] += row[c] / static_cast<double> (dsp::kNumModes);
        }
        printRow (dsp::kModeNames[m], row);
    }
    printRow ("mean", columnMean); // its last cell is the grand mean

    const auto reset48 = resetMilliseconds (48000.0, input, work);
    const auto reset192 = resetMilliseconds (192000.0, input, work);
    const auto* prefix = csv ? "# " : "";
    std::printf ("%ssizeof(DelayEngine) = %zu bytes\n", prefix, sizeof (dsp::DelayEngine));
    std::printf ("%sreset() at 48 kHz  = %.3f ms\n", prefix, reset48);
    std::printf ("%sreset() at 192 kHz = %.3f ms\n", prefix, reset192);
    return 0;
}
