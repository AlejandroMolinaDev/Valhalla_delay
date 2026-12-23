// null_compare: null test between two directories written by null_render.
//
//   null_compare <dirA> <dirB> [--threshold-db <dB>]      (default -120)
//
// <dirA> is the reference. Only files that are not identical are listed.
// Exit code 0 if every residual peak is below the threshold, 1 otherwise
// (missing files, size mismatches and NaN / Inf differences always fail).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    bool readFloats (const fs::path& path, std::vector<float>& out)
    {
        std::ifstream f (path, std::ios::binary | std::ios::ate);
        if (! f)
            return false;
        const auto bytes = static_cast<std::size_t> (f.tellg());
        if (bytes % sizeof (float) != 0)
            return false;
        out.resize (bytes / sizeof (float));
        f.seekg (0);
        f.read (reinterpret_cast<char*> (out.data()), static_cast<std::streamsize> (bytes));
        return static_cast<bool> (f);
    }

    double toDb (double gain)
    {
        return gain > 0.0 ? 20.0 * std::log10 (gain) : -std::numeric_limits<double>::infinity();
    }

    void collect (const fs::path& dir, std::set<std::string>& names)
    {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator (dir, ec))
            if (entry.path().extension() == ".f32")
                names.insert (entry.path().filename().string());
        if (ec)
            std::fprintf (stderr, "cannot read %s: %s\n", dir.c_str(), ec.message().c_str());
    }
} // namespace

int main (int argc, char** argv)
{
    std::vector<std::string> dirs;
    double thresholdDb = -120.0;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg (argv[i]);
        if (arg == "--threshold-db" && i + 1 < argc)
        {
            char* end = nullptr;
            thresholdDb = std::strtod (argv[++i], &end);
            if (end == argv[i] || *end != '\0')
            {
                std::fprintf (stderr, "bad threshold: %s\n", argv[i]);
                return 2;
            }
        }
        else
            dirs.push_back (arg);
    }
    if (dirs.size() != 2)
    {
        std::printf ("usage: null_compare <dirA> <dirB> [--threshold-db <dB>]\n");
        return 2;
    }

    std::set<std::string> names;
    collect (dirs[0], names);
    collect (dirs[1], names);

    std::size_t identical = 0, below = 0, failures = 0;
    double worstPeak = 0.0;
    std::string worstName;

    for (const auto& name : names)
    {
        std::vector<float> a, b;
        const auto okA = readFloats (fs::path (dirs[0]) / name, a);
        const auto okB = readFloats (fs::path (dirs[1]) / name, b);
        if (! okA || ! okB)
        {
            std::printf ("%s: FAIL missing or unreadable in %s\n", name.c_str(), dirs[okA ? 1 : 0].c_str());
            ++failures;
            continue;
        }
        if (a.size() != b.size())
        {
            std::printf ("%s: FAIL size mismatch (%zu vs %zu floats)\n", name.c_str(), a.size(), b.size());
            ++failures;
            continue;
        }

        double peak = 0.0, residual = 0.0, signal = 0.0;
        std::size_t first = a.size();
        bool nonFinite = false;
        for (std::size_t i = 0; i < a.size(); ++i)
        {
            if (! std::isfinite (a[i]) || ! std::isfinite (b[i]))
            {
                nonFinite = true;
                first = std::min (first, i);
                continue;
            }
            signal += static_cast<double> (a[i]) * static_cast<double> (a[i]);
            if (a[i] == b[i]) // -0 equals +0
                continue;
            const auto d = std::abs (static_cast<double> (a[i]) - static_cast<double> (b[i]));
            first = std::min (first, i);
            peak = std::max (peak, d);
            residual += d * d;
        }

        if (! nonFinite && first == a.size())
        {
            ++identical;
            ++below;
            continue;
        }

        const auto n = static_cast<double> (std::max<std::size_t> (1, a.size()));
        const auto rmsResidual = std::sqrt (residual / n);
        const auto rmsSignal = std::sqrt (signal / n);
        const auto pass = ! nonFinite && toDb (peak) < thresholdDb;
        std::printf ("%s: peak %.1f dBFS, rms %.1f dBFS, rel %.1f dB, first diff at frame %zu %s%s%s\n",
                     name.c_str(), toDb (peak), toDb (rmsResidual),
                     rmsSignal > 0.0 ? toDb (rmsResidual / rmsSignal) : std::numeric_limits<double>::infinity(),
                     first / 2, first % 2 == 0 ? "L" : "R", nonFinite ? " NaN/Inf" : "", pass ? "" : " FAIL");

        if (! nonFinite && toDb (peak) < -120.0)
            ++below;
        if (! pass)
            ++failures;
        const auto rank = nonFinite ? std::numeric_limits<double>::infinity() : peak;
        if (rank > worstPeak)
        {
            worstPeak = rank;
            worstName = name;
        }
    }

    std::printf ("\ntotal %zu, bit-identical %zu, peak residual below -120 dBFS %zu, failed %zu (threshold %.1f dBFS)\n",
                 names.size(), identical, below, failures, thresholdDb);
    if (! worstName.empty())
        std::printf ("worst: %s, peak %.1f dBFS\n", worstName.c_str(), toDb (worstPeak));
    if (names.empty())
        std::printf ("FAIL: nothing to compare\n");

    return (failures == 0 && ! names.empty()) ? 0 : 1;
}
