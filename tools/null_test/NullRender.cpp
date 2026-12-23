// null_render: renders a fixed list of scenarios through DelayEngine (public API
// only) so that two versions of source/dsp can be compared sample by sample.
//
//   null_render <outdir>    writes <outdir>/<scenario>.f32 (interleaved stereo float32)

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "dsp/DelayEngine.h"
#include "dsp/core/Denormals.h"
#include "dsp/core/Random.h"

using namespace oe;

namespace
{
    constexpr double kFs = 48000.0;
    constexpr double kTwoPi = 6.283185307179586;

    struct Signal
    {
        std::vector<float> l, r;
    };

    /** Noise bursts and plucked tones separated by silence gaps, peak about -6 dBFS. */
    Signal makeInput (std::size_t n, double fs, std::uint32_t seed)
    {
        Signal s { std::vector<float> (n, 0.0f), std::vector<float> (n, 0.0f) };
        dsp::FastRandom rngL (seed), rngR (seed * 7919u + 13u), rngNote (seed * 31u + 5u);
        const auto cycle = static_cast<std::size_t> (0.65 * fs);
        double freqL = 220.0, freqR = 330.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const auto pos = i % cycle;
            const auto t = static_cast<double> (pos) / fs;
            if (pos == 0)
            {
                freqL = 110.0 * (1.0 + 7.0 * static_cast<double> (rngNote.nextUnipolar()));
                freqR = 110.0 * (1.0 + 7.0 * static_cast<double> (rngNote.nextUnipolar()));
            }
            if (t < 0.07) // noise burst
            {
                s.l[i] = 0.5f * rngL.nextBipolar();
                s.r[i] = 0.5f * rngR.nextBipolar();
            }
            else if (t >= 0.25 && t < 0.45) // pluck
            {
                const auto u = t - 0.25;
                const auto env = 0.5 * std::exp (-u * 14.0) * std::min (1.0, u * 2000.0);
                s.l[i] = static_cast<float> (env * std::sin (kTwoPi * freqL * u));
                s.r[i] = static_cast<float> (env * std::sin (kTwoPi * freqR * u));
            }
        }
        return s;
    }

    /** Changes parameters / bypass as a function of the time (s) at the start of a block. */
    using Automation = std::function<void (double, dsp::EngineParams&, bool&)>;

    struct Scenario
    {
        std::string name;
        dsp::EngineParams params;
        double seconds = 2.0;
        double fs = kFs;
        std::vector<int> blocks { 512 };
        Automation automate;
        double blowUpAt = -1.0; // time of one huge input sample (forces the engine's self-reset)
        bool reprepare = false; // second half after prepare() at twice the rate
    };

    dsp::EngineParams baseParams (dsp::Mode mode, dsp::Style style, dsp::Era era)
    {
        dsp::EngineParams p;
        p.mode = mode;
        p.style = style;
        p.era = era;
        p.syncL = p.syncR = 0;
        p.delayLMs = 330.0f;
        p.delayRMs = 410.0f;
        p.feedback = 0.6f;
        p.mix = 0.55f;
        p.width = 0.8f;
        p.spreadMs = 7.0f;
        p.spacing = 0.4f;
        p.modRateHz = 1.3f;
        p.modDepth = 0.35f;
        p.wow = 0.4f;
        p.flutter = 0.3f;
        p.age = 0.45f;
        p.duck = 0.3f;
        p.driveDb = 6.0f;
        p.diffAmount = 0.0f;
        return p;
    }

    std::string slug (const char* text)
    {
        std::string out;
        for (const char* c = text; *c != '\0'; ++c)
        {
            if (*c == ' ')
                continue;
            if (*c == '+')
                out += "Plus";
            else
                out += *c;
        }
        return out;
    }

    std::string modeSlug (int m) { return slug (dsp::kModeNames[static_cast<std::size_t> (m)]); }

    /** Index of the automation step that time t falls into. */
    int stepAt (double t, double interval) { return static_cast<int> (t / interval); }

    void addStaticScenarios (std::vector<Scenario>& list)
    {
        // a. every mode x style x era.
        int combo = 0;
        for (int m = 0; m < dsp::kNumModes; ++m)
            for (int s = 0; s < dsp::kNumStyles; ++s)
                for (int e = 0; e < dsp::kNumEras; ++e, ++combo)
                {
                    Scenario sc;
                    sc.name = "a_" + modeSlug (m) + "_" + slug (dsp::kStyleNames[static_cast<std::size_t> (s)]) + "_"
                              + slug (dsp::kEraNames[static_cast<std::size_t> (e)]);
                    sc.params = baseParams (static_cast<dsp::Mode> (m), static_cast<dsp::Style> (s), static_cast<dsp::Era> (e));
                    sc.params.diffAmount = (combo % 2 == 0) ? 0.0f : 0.6f;
                    list.push_back (sc);
                }

        // b. per mode: very short delays, runaway feedback, other sample rates.
        for (int m = 0; m < dsp::kNumModes; ++m)
        {
            const auto base = baseParams (static_cast<dsp::Mode> (m), dsp::Style::Single, dsp::Era::Present);
            const auto prefix = "b_" + modeSlug (m);

            const std::pair<const char*, float> delays[] { { "0ms", 0.0f }, { "0p5ms", 0.5f }, { "3ms", 3.0f }, { "12ms", 12.0f } };
            for (const auto& [label, ms] : delays)
            {
                Scenario sc;
                sc.name = prefix + "_delay" + label;
                sc.params = base;
                sc.params.delayLMs = sc.params.delayRMs = ms;
                sc.params.spreadMs = 0.0f;
                sc.seconds = 1.0;
                list.push_back (sc);
            }

            Scenario hot;
            hot.name = prefix + "_runaway";
            hot.params = base;
            hot.params.feedback = 1.2f;
            hot.params.driveDb = 24.0f;
            hot.params.delayLMs = hot.params.delayRMs = 90.0f;
            list.push_back (hot);

            const std::pair<const char*, double> rates[] { { "44k1", 44100.0 }, { "96k", 96000.0 }, { "192k", 192000.0 } };
            for (const auto& [label, fs] : rates)
            {
                Scenario sc;
                sc.name = prefix + "_" + label;
                sc.params = base;
                sc.fs = fs;
                sc.seconds = 1.0;
                list.push_back (sc);
            }
        }

        // d. heavy diffusion, large and small.
        for (int m = 0; m < dsp::kNumModes; ++m)
            for (const bool large : { true, false })
            {
                Scenario sc;
                sc.name = "d_" + modeSlug (m) + (large ? "_diff91_size100" : "_diff91_size10");
                sc.params = baseParams (static_cast<dsp::Mode> (m), dsp::Style::Single, dsp::Era::Present);
                sc.params.diffAmount = 0.91f;
                sc.params.diffSize = large ? 1.0f : 0.1f;
                list.push_back (sc);
            }
    }

    void addAutomationScenarios (std::vector<Scenario>& list)
    {
        const auto add = [&list] (std::string name, const dsp::EngineParams& p, double seconds, Automation automate)
        {
            Scenario sc;
            sc.name = std::move (name);
            sc.params = p;
            sc.seconds = seconds;
            sc.blocks = { 1, 7, 64, 513, 32, 4096 };
            sc.automate = std::move (automate);
            list.push_back (std::move (sc));
        };

        for (int m = 0; m < dsp::kNumModes; ++m)
        {
            const auto mode = static_cast<dsp::Mode> (m);
            const auto p = baseParams (mode, dsp::Style::Single, dsp::Era::Present);
            const auto id = modeSlug (m);

            const Automation timeSweep = [] (double t, dsp::EngineParams& q, bool&)
            {
                if (t < 1.5) // continuous sweep
                {
                    q.delayLMs = static_cast<float> (400.0 - 250.0 * t);
                    q.delayRMs = static_cast<float> (50.0 + 300.0 * t);
                }
                else // jumps, including to and from zero
                {
                    const float jumps[] { 600.0f, 20.0f, 250.0f, 0.0f, 1.0f, 480.0f, 75.0f };
                    const auto k = stepAt (t - 1.5, 0.22) % 7;
                    q.delayLMs = jumps[k];
                    q.delayRMs = jumps[(k + 3) % 7];
                }
            };
            add ("c_time_" + id, p, 3.2, timeSweep);

            auto xf = p;
            xf.digitalTimeCrossfade = true;
            add ("c_xfade_" + id, xf, 3.2, timeSweep);

            add ("c_era_" + id, p, 2.4, [] (double t, dsp::EngineParams& q, bool&)
            {
                const auto k = t < 1.8 ? stepAt (t, 0.3) : stepAt (t, 0.012); // then faster than the crossfade
                q.era = static_cast<dsp::Era> (k % dsp::kNumEras);
            });

            add ("c_style_" + id, p, 3.0, [] (double t, dsp::EngineParams& q, bool&)
            {
                const auto k = t < 2.4 ? stepAt (t, 0.28) : stepAt (t, 0.01);
                q.style = static_cast<dsp::Style> (k % dsp::kNumStyles);
            });

            auto pd = p;
            pd.style = dsp::Style::Dual;
            add ("c_knobs_" + id, pd, 4.0, [] (double t, dsp::EngineParams& q, bool&)
            {
                const auto k = stepAt (t, 0.17);
                const auto pick = [k] (int stride, float a, float b, float c)
                {
                    const float v[] { a, b, c };
                    return v[(k / stride) % 3];
                };
                q.duck = pick (1, 0.0f, 1.0f, 0.4f);
                q.mix = pick (2, 1.0f, 0.2f, 0.0f);
                q.width = pick (1, -1.0f, 0.0f, 1.0f);
                q.feedback = pick (3, 0.2f, 1.1f, 0.7f);
                q.lowCutHz = pick (1, 20.0f, 700.0f, 120.0f);
                q.highCutHz = pick (2, 18000.0f, 1500.0f, 6000.0f);
                q.diffAmount = pick (2, 0.0f, 0.5f, 1.0f); // includes off -> on -> off
                q.diffSize = pick (1, 0.2f, 0.9f, 0.55f);
                q.driveDb = pick (2, 0.0f, 18.0f, 9.0f);
                q.age = pick (3, 0.1f, 1.0f, 0.0f);
                q.res = pick (1, 0.0f, 0.9f, 0.4f);
                q.pitchMix = pick (1, 1.0f, 0.0f, 0.6f);
                q.pitchShiftSt = pick (2, -12.0f, 7.0f, 19.0f);
                q.pitchDetuneCents = pick (1, 0.0f, 40.0f, 10.0f);
                q.freqShiftHz = pick (1, -250.0f, 3.0f, 500.0f);
                q.freqDetuneHz = pick (2, 0.0f, 12.0f, 1.0f);
                q.modRateHz = pick (1, 0.05f, 8.0f, 1.0f);
                q.modDepth = pick (2, 0.0f, 1.0f, 0.3f);
                q.wow = pick (1, 1.0f, 0.0f, 0.5f);
                q.flutter = pick (2, 1.0f, 0.0f, 0.5f);
                q.ratio = pick (1, 0.25f, 0.75f, 1.0f);
                q.spreadMs = pick (1, 0.0f, 40.0f, 100.0f);
                q.syncL = (k / 4) % 2 == 0 ? 0 : 8;
                q.bpm = (k / 8) % 2 == 0 ? 120.0 : 171.0;
            });

            auto pq = p;
            pq.style = dsp::Style::Quad;
            pq.diffAmount = 0.3f;
            add ("c_quad_" + id, pq, 3.6, [] (double t, dsp::EngineParams& q, bool&)
            {
                const auto k = stepAt (t, 0.19);
                const auto bits = static_cast<unsigned> ((k * 7 + 15) % 16); // every on/off combination, none on included
                for (std::size_t h = 0; h < 4; ++h)
                    q.taps[h] = ((bits >> h) & 1u) != 0u;
                q.quadFeedback = (k / 3) % 2 == 0 ? dsp::QuadFeedback::Repeat : dsp::QuadFeedback::Swell;
                q.spacing = static_cast<float> ((k / 5) % 3) * 0.5f;
            });

            auto pb = p;
            pb.diffAmount = 0.4f;
            add ("c_bypass_" + id, pb, 4.5, [] (double t, dsp::EngineParams&, bool& bypass)
            {
                bypass = (t >= 0.5 && t < 1.9)     // long: fully bypassed and cleared
                         || (t >= 2.4 && t < 2.42) // quick toggle
                         || (t >= 2.9 && t < 2.99) // fully bypassed, clearing interrupted
                         || (t >= 3.3 && t < 3.33);
            });
        }

        // Diffusion switched off while bypassed, then on again after the release.
        for (int m = 0; m < dsp::kNumModes; ++m)
        {
            auto p = baseParams (static_cast<dsp::Mode> (m), dsp::Style::Single, dsp::Era::Present);
            p.diffAmount = 0.5f;
            add ("c_diffbypass_" + modeSlug (m), p, 2.4, [] (double t, dsp::EngineParams& q, bool& bypass)
            {
                bypass = t >= 0.6 && t < 0.9;
                q.diffAmount = t >= 0.7 && t < 1.5 ? 0.0f : 0.5f;
            });
        }

        // Mode changes, slow and faster than the crossfade, in every style.
        for (int s = 0; s < dsp::kNumStyles; ++s)
        {
            auto p = baseParams (dsp::Mode::Tape, static_cast<dsp::Style> (s), dsp::Era::Present);
            p.diffAmount = 0.35f;
            add ("c_modes_" + slug (dsp::kStyleNames[static_cast<std::size_t> (s)]), p, 6.0,
                 [] (double t, dsp::EngineParams& q, bool&)
            {
                const auto k = t < 4.25 ? stepAt (t, 0.125) : stepAt (t, 0.011) * 5;
                q.mode = static_cast<dsp::Mode> (k % dsp::kNumModes);
                q.era = static_cast<dsp::Era> ((k / 7) % dsp::kNumEras);
            });
        }

        // NaN / blow-up recovery and a sample-rate change on a used engine.
        for (int m = 0; m < dsp::kNumModes; ++m)
        {
            auto p = baseParams (static_cast<dsp::Mode> (m), dsp::Style::Single, dsp::Era::Present);
            p.diffAmount = 0.5f;
            add ("c_blowup_" + modeSlug (m), p, 2.0, {});
            list.back().blowUpAt = 0.8;
            add ("c_reprepare_" + modeSlug (m), p, 1.6, {});
            list.back().reprepare = true;
        }
    }

    void run (dsp::DelayEngine& engine, const Scenario& sc, Signal& s, double fs)
    {
        auto params = sc.params;
        bool bypass = false;
        engine.prepare (fs);
        engine.setBypassed (false);
        std::size_t pos = 0, k = 0;
        while (pos < s.l.size())
        {
            if (sc.automate)
                sc.automate (static_cast<double> (pos) / fs, params, bypass);
            engine.setParameters (params);
            engine.setBypassed (bypass);
            const auto n = std::min (static_cast<std::size_t> (sc.blocks[k++ % sc.blocks.size()]), s.l.size() - pos);
            engine.process (s.l.data() + pos, s.r.data() + pos, static_cast<int> (n));
            pos += n;
        }
    }

    bool renderScenario (const Scenario& sc, const std::filesystem::path& dir)
    {
        dsp::ScopedFlushDenormals ftz;
        dsp::DelayEngine engine;

        auto s = makeInput (static_cast<std::size_t> (sc.seconds * sc.fs), sc.fs, 1234u);
        if (sc.blowUpAt >= 0.0)
            s.l[static_cast<std::size_t> (sc.blowUpAt * sc.fs)] = 1.0e6f;
        run (engine, sc, s, sc.fs);

        if (sc.reprepare)
        {
            for (const auto fs : { 2.0 * sc.fs, sc.fs })
            {
                auto more = makeInput (static_cast<std::size_t> (0.8 * fs), fs, 99u);
                run (engine, sc, more, fs);
                s.l.insert (s.l.end(), more.l.begin(), more.l.end());
                s.r.insert (s.r.end(), more.r.begin(), more.r.end());
            }
        }

        std::vector<float> inter (2 * s.l.size());
        for (std::size_t i = 0; i < s.l.size(); ++i)
        {
            inter[2 * i] = s.l[i];
            inter[2 * i + 1] = s.r[i];
        }
        std::ofstream f (dir / (sc.name + ".f32"), std::ios::binary);
        f.write (reinterpret_cast<const char*> (inter.data()), static_cast<std::streamsize> (inter.size() * sizeof (float)));
        f.close();
        return f.good();
    }
} // namespace

int main (int argc, char** argv)
{
    if (argc != 2)
    {
        std::printf ("usage: null_render <outdir>\n");
        return 2;
    }
    const std::filesystem::path dir (argv[1]);
    std::filesystem::create_directories (dir);

    std::vector<Scenario> list;
    addStaticScenarios (list);
    addAutomationScenarios (list);

    std::atomic<std::size_t> next { 0 };
    std::atomic<int> failures { 0 };
    const auto worker = [&]
    {
        for (auto i = next.fetch_add (1); i < list.size(); i = next.fetch_add (1))
        {
            try
            {
                if (renderScenario (list[i], dir))
                    continue;
                std::fprintf (stderr, "cannot write %s\n", list[i].name.c_str());
            }
            catch (const std::exception& e)
            {
                std::fprintf (stderr, "%s: %s\n", list[i].name.c_str(), e.what());
            }
            ++failures;
        }
    };

    const auto count = std::clamp (std::thread::hardware_concurrency(), 1u, 4u);
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < count; ++t)
        threads.emplace_back (worker);
    for (auto& t : threads)
        t.join();

    std::printf ("rendered %zu scenarios to %s\n", list.size(), argv[1]);
    return failures.load() == 0 ? 0 : 1;
}
