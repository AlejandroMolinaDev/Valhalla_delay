// The libm replacements of core/FastMath.h, the two-lane types of core/Simd.h
// and the stereo filters of core/Filters.h. The optimised paths rely on them
// being as accurate as libm and lane-for-lane identical to scalar code.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <vector>

#include "dsp/core/FastMath.h"
#include "dsp/core/Filters.h"
#include "dsp/core/Random.h"

using namespace oe::dsp;

namespace
{
    // Bit equality: tells -0.0 from +0.0 and treats equal NaNs as equal.
    bool same (double a, double b) { return std::bit_cast<std::uint64_t> (a) == std::bit_cast<std::uint64_t> (b); }
    bool same (float a, float b) { return std::bit_cast<std::uint32_t> (a) == std::bit_cast<std::uint32_t> (b); }
    bool same (Double2 v, double l, double r) { return same (v.left(), l) && same (v.right(), r); }
    bool same (Float2 v, float l, float r) { return same (v.left(), l) && same (v.right(), r); }

    /** Reference sin (2 pi p), p in [0, 1]. The phase is folded onto an eighth
        of a turn first (exact subtractions): multiplying p itself by 2 pi would
        round the angle by up to 1e-15 where long double is just double (MSVC, ARM). */
    long double sinReference (double p)
    {
        constexpr double kTwoPi = 6.283185307179586476925;
        const auto quarter = static_cast<int> (std::floor (4.0 * p + 0.5));
        const auto angle = static_cast<long double> (kTwoPi) * static_cast<long double> (p - 0.25 * quarter);
        switch (quarter % 4)
        {
            case 0:  return std::sin (angle);
            case 1:  return std::cos (angle);
            case 2:  return -std::sin (angle);
            default: return -std::cos (angle);
        }
    }

    /** Reference cos (2 pi p), folded in the same way. */
    long double cosReference (double p)
    {
        constexpr double kTwoPi = 6.283185307179586476925;
        const auto quarter = static_cast<int> (std::floor (4.0 * p + 0.5));
        const auto angle = static_cast<long double> (kTwoPi) * static_cast<long double> (p - 0.25 * quarter);
        switch (quarter % 4)
        {
            case 0:  return std::cos (angle);
            case 1:  return -std::sin (angle);
            case 2:  return -std::cos (angle);
            default: return std::sin (angle);
        }
    }

    /** Phases in [0, 1]: a dense sweep plus the fold points and their neighbours. */
    std::vector<double> phases()
    {
        std::vector<double> p;
        constexpr int kSteps = 1 << 20;
        for (int i = 0; i <= kSteps; ++i)
            p.push_back (static_cast<double> (i) / kSteps);
        FastRandom rng (3);
        for (int i = 0; i < 200000; ++i)
            p.push_back (std::clamp (0.5 + 0.5 * static_cast<double> (rng.nextBipolar()) + 1.0e-9 * i / 200000.0, 0.0, 1.0));
        for (const double edge : { 0.0, 0.25, 0.5, 0.75, 1.0 })
            for (const double toward : { -1.0, 2.0 })
                p.push_back (std::clamp (std::nextafter (edge, toward), 0.0, 1.0));
        p.push_back (std::numeric_limits<double>::denorm_min());
        return p;
    }
} // namespace

TEST_CASE ("sinTurns matches sin (2 pi p) and its quarter-turn shift matches cos", "[fastmath]")
{
    double worstSin = 0.0, worstCos = 0.0;
    for (const double p : phases())
    {
        const auto s = static_cast<long double> (sinTurns (p));
        const auto c = static_cast<long double> (sinTurns (quarterTurnAhead (p)));
        worstSin = std::max (worstSin, static_cast<double> (std::abs (s - sinReference (p))));
        worstCos = std::max (worstCos, static_cast<double> (std::abs (c - cosReference (p))));
    }
    INFO ("worst sin error " << worstSin << ", worst cos error " << worstCos);
    REQUIRE (worstSin < 1.0e-15);
    REQUIRE (worstCos < 1.0e-15);

    REQUIRE (sinTurns (0.0) == 0.0);
    REQUIRE (sinTurns (0.25) == 1.0);
    REQUIRE (sinTurns (0.5) == 0.0);
    REQUIRE (sinTurns (0.75) == -1.0);
    REQUIRE (sinTurns (1.0) == 0.0);
}

TEST_CASE ("expFast matches exp", "[fastmath]")
{
    const auto worstRelative = [] (double lo, double hi, int steps)
    {
        double worst = 0.0;
        for (int i = 0; i <= steps; ++i)
        {
            const auto x = lo + (hi - lo) * static_cast<double> (i) / steps;
            const auto ref = std::exp (static_cast<long double> (x));
            worst = std::max (worst, static_cast<double> (std::abs ((static_cast<long double> (expFast (x)) - ref) / ref)));
        }
        return worst;
    };
    // The LFO and the Phaser stay within [-8, 8]; the wide range covers the argument reduction.
    const auto used = worstRelative (-10.0, 10.0, 1000000);
    const auto wide = worstRelative (-600.0, 600.0, 1000000);
    INFO ("worst relative error: used range " << used << ", wide range " << wide);
    REQUIRE (used < 1.0e-15);
    REQUIRE (wide < 1.0e-15);
    REQUIRE (expFast (0.0) == 1.0);
}

TEST_CASE ("floorFast, roundFast and wrapPhase give the std results", "[fastmath]")
{
    // Compared by value: for results that are zero the sign may differ from libm.
    const auto checkFloor = [] (double x)
    {
        for (const double v : { x, std::nextafter (x, -1.0e300), std::nextafter (x, 1.0e300) })
        {
            INFO ("floor " << v);
            REQUIRE (floorFast (v) == std::floor (v));
        }
    };
    const auto checkRound = [] (float x)
    {
        for (const float v : { x, std::nextafter (x, -1.0e30f), std::nextafter (x, 1.0e30f) })
        {
            INFO ("round " << v);
            REQUIRE (roundFast (v) == std::round (v));
        }
    };

    for (int i = -5000; i <= 5000; ++i) // integers and .5 ties
    {
        checkFloor (0.5 * i);
        checkRound (0.5f * static_cast<float> (i));
    }
    for (const double big : { 1.0e6 + 0.5, 4294967296.0, 4503599627370495.5, 1.0e18 })
    {
        checkFloor (big);
        checkFloor (-big);
    }
    for (const float big : { 65535.5f, 1048575.5f, 8388600.0f })
    {
        checkRound (big);
        checkRound (-big);
    }
    FastRandom rng (17);
    for (int i = 0; i < 100000; ++i)
    {
        checkFloor (1.0e5 * static_cast<double> (rng.nextBipolar()));
        checkRound (4.0e4f * rng.nextBipolar());
    }

    // wrapPhase: its contract is a phase that moved by less than one cycle.
    const auto checkWrap = [] (double p)
    {
        if (p < -1.0 || p >= 2.0)
            return;
        INFO ("wrap " << p);
        REQUIRE (wrapPhase (p) == p - std::floor (p));
    };
    for (const double edge : { -1.0, -0.5, 0.0, 0.5, 1.0, 1.5, 2.0, -1.0e-20, 1.0e-20 })
        for (const double v : { edge, std::nextafter (edge, -10.0), std::nextafter (edge, 10.0) })
            checkWrap (v);
    for (int i = -100000; i < 200000; ++i)
        checkWrap (static_cast<double> (i) / 100000.0);
}

TEST_CASE ("Double2 kernels are bit-identical to the scalar ones", "[fastmath][simd]")
{
    const auto p = phases();
    for (std::size_t i = 0; i < p.size(); ++i)
    {
        const auto a = p[i], b = p[p.size() - 1 - i];
        const Double2 v (a, b);
        // REQUIRE only on failure: hundreds of thousands of assertions are slow.
        if (! same (sinTurns (v), sinTurns (a), sinTurns (b))
            || ! same (quarterTurnAhead (v), quarterTurnAhead (a), quarterTurnAhead (b)))
            FAIL ("lanes differ at phases " << a << ", " << b);
    }
}

TEST_CASE ("Double2 and Float2 element-wise operations", "[simd]")
{
    constexpr auto nan = std::numeric_limits<double>::quiet_NaN();
    constexpr auto inf = std::numeric_limits<double>::infinity();
    const std::array<double, 10> values { -inf, -3.5, -1.0, -0.0, 0.0, 0.1, 1.0, 2.5, inf, 1.0e-310 };

    for (const double a : values)
        for (const double b : values)
        {
            INFO ("a " << a << " b " << b);
            const Double2 x (a, b), y (b, a);
            REQUIRE (x.left() == a);
            REQUIRE (x.right() == b);
            if (! std::isinf (a) && ! std::isinf (b) && a != 0.0 && b != 0.0)
            {
                REQUIRE (same (x + y, a + b, b + a));
                REQUIRE (same (x - y, a - b, b - a));
                REQUIRE (same (x * y, a * b, b * a));
                REQUIRE (same (x / y, a / b, b / a));
            }
            REQUIRE (same (select (x > y, x, y), a > b ? a : b, b > a ? b : a));
            REQUIRE (same (select (x < y, x, y), a < b ? a : b, b < a ? b : a));
            REQUIRE (same (abs (x), std::abs (a), std::abs (b)));
            if (a != b) // the sign of an equal-zero min / max is not specified
            {
                REQUIRE (same (atMost (x, y), std::min (a, b), std::min (b, a)));
                REQUIRE (same (atLeast (x, y), std::max (a, b), std::max (b, a)));
            }

            const auto fa = static_cast<float> (a), fb = static_cast<float> (b);
            const Float2 fx (fa, fb), fy (fb, fa);
            if (std::isfinite (fa) && std::isfinite (fb) && fa != 0.0f && fb != 0.0f)
            {
                REQUIRE (same (fx + fy, fa + fb, fb + fa));
                REQUIRE (same (fx - fy, fa - fb, fb - fa));
                REQUIRE (same (fx * fy, fa * fb, fb * fa));
                REQUIRE (same (fx / fy, fa / fb, fb / fa));
            }
            REQUIRE (same (select (fx > fy, fx, fy), select (fa > fb, fa, fb), select (fb > fa, fb, fa)));
            REQUIRE (same (select (fx < fy, fx, fy), select (fa < fb, fa, fb), select (fb < fa, fb, fa)));
            REQUIRE (any (fx > fy) == (any (fa > fb) || any (fb > fa)));
            REQUIRE (same (abs (fx), std::abs (fa), std::abs (fb)));
            REQUIRE (same (copySign (fx, fy), std::copysign (fa, fb), std::copysign (fb, fa)));
            REQUIRE (same (toDouble (fx), static_cast<double> (fa), static_cast<double> (fb)));
            REQUIRE (same (toFloat (x), fa, fb));
        }

    // any() looks at the two used lanes only.
    REQUIRE_FALSE (any (Float2 (0.0f) > Float2 (0.0f)));
    REQUIRE (any (Float2 (1.0f, 0.0f) > Float2 (0.0f)));
    REQUIRE (any (Float2 (0.0f, 1.0f) > Float2 (0.0f)));

    // A NaN in the signal operand survives min / max / clamp, in its own lane only.
    const Double2 signal (nan, 5.0), lo (-1.0), hi (1.0);
    for (const auto r : { atMost (signal, hi), atLeast (signal, lo), clamp (signal, lo, hi) })
        REQUIRE (std::isnan (r.left()));
    REQUIRE (clamp (signal, lo, hi).right() == 1.0);
    REQUIRE (same (clamp (Double2 (-7.0, 0.25), lo, hi), -1.0, 0.25));
    REQUIRE (same (sqrt (Double2 (2.0, 9.0)), std::sqrt (2.0), 3.0));
}

TEST_CASE ("Stereo filters are bit-identical to two mono filters", "[simd][filters]")
{
    constexpr double fs = 48000.0;
    FastRandom rngL (1), rngR (2);

    StereoSvf svf;
    Svf svfL, svfR;
    StereoOnePole lp, hp;
    OnePole lpL, lpR, hpL, hpR;
    // No mono class exists for these two: feed each channel to both lanes of its own instance.
    StereoDcBlocker dc, dcL, dcR;
    dc.setup (fs);
    dcL.setup (fs);
    dcR.setup (fs);
    StereoButterworth bw2, bw2L, bw2R, bw4, bw4L, bw4R;
    for (auto* b : { &bw2, &bw2L, &bw2R })
        b->setup (3000.0, 2, fs);
    for (auto* b : { &bw4, &bw4L, &bw4R })
        b->setup (5000.0, 4, fs);

    for (int i = 0; i < 20000; ++i)
    {
        if (i % 500 == 0) // modulated cutoffs, including the clamped extremes
        {
            const auto hz = i % 1000 == 0 ? 0.0 + i : 30000.0 - i;
            svf.setup (hz, 0.8, fs);
            svfL.setup (hz, 0.8, fs);
            svfR.setup (hz, 0.8, fs);
            lp.setup (hz, fs);
            lpL.setup (hz, fs);
            lpR.setup (hz, fs);
            hp.setup (0.5 * hz, fs);
            hpL.setup (0.5 * hz, fs);
            hpR.setup (0.5 * hz, fs);
        }
        const auto l = static_cast<double> (rngL.nextBipolar());
        const auto r = static_cast<double> (rngR.nextBipolar());
        const Double2 x (l, r);

        const auto s = svf.process (x);
        const auto sl = svfL.process (l);
        const auto sr = svfR.process (r);
        const bool ok = same (s.lp, sl.lp, sr.lp) && same (s.bp, sl.bp, sr.bp) && same (s.hp, sl.hp, sr.hp)
                     && same (lp.lowpass (x), lpL.lowpass (l), lpR.lowpass (r))
                     && same (hp.highpass (x), hpL.highpass (l), hpR.highpass (r))
                     && same (dc.process (x), dcL.process (Double2 (l)).left(), dcR.process (Double2 (r)).left())
                     && same (bw2.process (x), bw2L.process (Double2 (l)).left(), bw2R.process (Double2 (r)).left())
                     && same (bw4.process (x), bw4L.process (Double2 (l)).left(), bw4R.process (Double2 (r)).left());
        if (! ok)
            FAIL ("stereo and mono differ at sample " << i);
    }
    SUCCEED();
}
