#pragma once

#include <algorithm>
#include <cmath>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
 #include <emmintrin.h>
 #define OE_SIMD_SSE2 1
#elif (defined(__aarch64__) || defined(__arm64__)) && ! defined(_MSC_VER)
 #include <arm_neon.h>
 #define OE_SIMD_NEON 1
#endif

namespace oe::dsp
{

// Two-lane vectors for stereo-parallel kernels: lane 0 = left, lane 1 = right.
//
// Only element-wise IEEE operations are used (no reciprocal estimates, no
// fused multiply-add), so a two-lane kernel returns exactly what the same
// scalar code returns for each channel. SSE2 is part of the x86-64 baseline
// and Advanced SIMD of AArch64: no run-time dispatch is needed.
//
// min / max / clamp let a NaN in the *signal* operand through, so the engine's
// blow-up detector still sees it.

#if OE_SIMD_SSE2

struct Mask2d { __m128d v; };
struct Mask2f { __m128 v; };

struct Double2
{
    __m128d v;

    Double2() noexcept : v (_mm_setzero_pd()) {}
    explicit Double2 (__m128d x) noexcept : v (x) {}
    explicit Double2 (double x) noexcept : v (_mm_set1_pd (x)) {}
    Double2 (double l, double r) noexcept : v (_mm_set_pd (r, l)) {}

    double left() const noexcept { return _mm_cvtsd_f64 (v); }
    double right() const noexcept { return _mm_cvtsd_f64 (_mm_unpackhi_pd (v, v)); }
};

inline Double2 operator+ (Double2 a, Double2 b) noexcept { return Double2 (_mm_add_pd (a.v, b.v)); }
inline Double2 operator- (Double2 a, Double2 b) noexcept { return Double2 (_mm_sub_pd (a.v, b.v)); }
inline Double2 operator* (Double2 a, Double2 b) noexcept { return Double2 (_mm_mul_pd (a.v, b.v)); }
inline Double2 operator/ (Double2 a, Double2 b) noexcept { return Double2 (_mm_div_pd (a.v, b.v)); }
inline Mask2d operator> (Double2 a, Double2 b) noexcept { return { _mm_cmpgt_pd (a.v, b.v) }; }
inline Mask2d operator< (Double2 a, Double2 b) noexcept { return { _mm_cmplt_pd (a.v, b.v) }; }
inline Double2 select (Mask2d m, Double2 a, Double2 b) noexcept { return Double2 (_mm_or_pd (_mm_and_pd (m.v, a.v), _mm_andnot_pd (m.v, b.v))); }
inline Double2 abs (Double2 a) noexcept { return Double2 (_mm_andnot_pd (_mm_set1_pd (-0.0), a.v)); }
inline Double2 sqrt (Double2 a) noexcept { return Double2 (_mm_sqrt_pd (a.v)); }
/** min / max against a constant bound; a NaN in x is returned as is. */
inline Double2 atMost (Double2 x, Double2 bound) noexcept { return Double2 (_mm_min_pd (bound.v, x.v)); }
inline Double2 atLeast (Double2 x, Double2 bound) noexcept { return Double2 (_mm_max_pd (bound.v, x.v)); }

struct Float2
{
    __m128 v; // the two upper lanes are zero / unused

    Float2() noexcept : v (_mm_setzero_ps()) {}
    explicit Float2 (__m128 x) noexcept : v (x) {}
    explicit Float2 (float x) noexcept : v (_mm_set1_ps (x)) {}
    Float2 (float l, float r) noexcept : v (_mm_unpacklo_ps (_mm_set_ss (l), _mm_set_ss (r))) {}

    float left() const noexcept { return _mm_cvtss_f32 (v); }
    float right() const noexcept { return _mm_cvtss_f32 (_mm_shuffle_ps (v, v, 1)); }
};

inline Float2 operator+ (Float2 a, Float2 b) noexcept { return Float2 (_mm_add_ps (a.v, b.v)); }
inline Float2 operator- (Float2 a, Float2 b) noexcept { return Float2 (_mm_sub_ps (a.v, b.v)); }
inline Float2 operator* (Float2 a, Float2 b) noexcept { return Float2 (_mm_mul_ps (a.v, b.v)); }
inline Float2 operator/ (Float2 a, Float2 b) noexcept { return Float2 (_mm_div_ps (a.v, b.v)); }
inline Mask2f operator> (Float2 a, Float2 b) noexcept { return { _mm_cmpgt_ps (a.v, b.v) }; }
inline Mask2f operator< (Float2 a, Float2 b) noexcept { return { _mm_cmplt_ps (a.v, b.v) }; }
inline Float2 select (Mask2f m, Float2 a, Float2 b) noexcept { return Float2 (_mm_or_ps (_mm_and_ps (m.v, a.v), _mm_andnot_ps (m.v, b.v))); }
inline bool any (Mask2f m) noexcept { return (_mm_movemask_ps (m.v) & 3) != 0; }
inline Float2 abs (Float2 a) noexcept { return Float2 (_mm_andnot_ps (_mm_set1_ps (-0.0f), a.v)); }
/** |magnitude| with the sign of `sign`. */
inline Float2 copySign (Float2 magnitude, Float2 sign) noexcept
{
    const auto bit = _mm_set1_ps (-0.0f);
    return Float2 (_mm_or_ps (_mm_andnot_ps (bit, magnitude.v), _mm_and_ps (bit, sign.v)));
}

inline Double2 toDouble (Float2 a) noexcept { return Double2 (_mm_cvtps_pd (a.v)); }
inline Float2 toFloat (Double2 a) noexcept { return Float2 (_mm_cvtpd_ps (a.v)); }

#elif OE_SIMD_NEON

struct Mask2d { uint64x2_t v; };
struct Mask2f { uint32x2_t v; };

struct Double2
{
    float64x2_t v;

    Double2() noexcept : v (vdupq_n_f64 (0.0)) {}
    explicit Double2 (float64x2_t x) noexcept : v (x) {}
    explicit Double2 (double x) noexcept : v (vdupq_n_f64 (x)) {}
    Double2 (double l, double r) noexcept : v (vsetq_lane_f64 (r, vdupq_n_f64 (l), 1)) {}

    double left() const noexcept { return vgetq_lane_f64 (v, 0); }
    double right() const noexcept { return vgetq_lane_f64 (v, 1); }
};

inline Double2 operator+ (Double2 a, Double2 b) noexcept { return Double2 (vaddq_f64 (a.v, b.v)); }
inline Double2 operator- (Double2 a, Double2 b) noexcept { return Double2 (vsubq_f64 (a.v, b.v)); }
inline Double2 operator* (Double2 a, Double2 b) noexcept { return Double2 (vmulq_f64 (a.v, b.v)); }
inline Double2 operator/ (Double2 a, Double2 b) noexcept { return Double2 (vdivq_f64 (a.v, b.v)); }
inline Mask2d operator> (Double2 a, Double2 b) noexcept { return { vcgtq_f64 (a.v, b.v) }; }
inline Mask2d operator< (Double2 a, Double2 b) noexcept { return { vcltq_f64 (a.v, b.v) }; }
inline Double2 select (Mask2d m, Double2 a, Double2 b) noexcept { return Double2 (vbslq_f64 (m.v, a.v, b.v)); }
inline Double2 abs (Double2 a) noexcept { return Double2 (vabsq_f64 (a.v)); }
inline Double2 sqrt (Double2 a) noexcept { return Double2 (vsqrtq_f64 (a.v)); }
inline Double2 atMost (Double2 x, Double2 bound) noexcept { return Double2 (vminq_f64 (bound.v, x.v)); }
inline Double2 atLeast (Double2 x, Double2 bound) noexcept { return Double2 (vmaxq_f64 (bound.v, x.v)); }

struct Float2
{
    float32x2_t v;

    Float2() noexcept : v (vdup_n_f32 (0.0f)) {}
    explicit Float2 (float32x2_t x) noexcept : v (x) {}
    explicit Float2 (float x) noexcept : v (vdup_n_f32 (x)) {}
    Float2 (float l, float r) noexcept : v (vset_lane_f32 (r, vdup_n_f32 (l), 1)) {}

    float left() const noexcept { return vget_lane_f32 (v, 0); }
    float right() const noexcept { return vget_lane_f32 (v, 1); }
};

inline Float2 operator+ (Float2 a, Float2 b) noexcept { return Float2 (vadd_f32 (a.v, b.v)); }
inline Float2 operator- (Float2 a, Float2 b) noexcept { return Float2 (vsub_f32 (a.v, b.v)); }
inline Float2 operator* (Float2 a, Float2 b) noexcept { return Float2 (vmul_f32 (a.v, b.v)); }
inline Float2 operator/ (Float2 a, Float2 b) noexcept { return Float2 (vdiv_f32 (a.v, b.v)); }
inline Mask2f operator> (Float2 a, Float2 b) noexcept { return { vcgt_f32 (a.v, b.v) }; }
inline Mask2f operator< (Float2 a, Float2 b) noexcept { return { vclt_f32 (a.v, b.v) }; }
inline Float2 select (Mask2f m, Float2 a, Float2 b) noexcept { return Float2 (vbsl_f32 (m.v, a.v, b.v)); }
inline bool any (Mask2f m) noexcept { return vget_lane_u64 (vreinterpret_u64_u32 (m.v), 0) != 0; }
inline Float2 abs (Float2 a) noexcept { return Float2 (vabs_f32 (a.v)); }
inline Float2 copySign (Float2 magnitude, Float2 sign) noexcept
{
    return Float2 (vbsl_f32 (vdup_n_u32 (0x80000000u), sign.v, magnitude.v));
}

inline Double2 toDouble (Float2 a) noexcept { return Double2 (vcvt_f64_f32 (a.v)); }
inline Float2 toFloat (Double2 a) noexcept { return Float2 (vcvt_f32_f64 (a.v)); }

#else // portable fallback

struct Mask2d { bool l, r; };
struct Mask2f { bool l, r; };

struct Double2
{
    double l = 0.0, r = 0.0;

    Double2() noexcept = default;
    explicit Double2 (double x) noexcept : l (x), r (x) {}
    Double2 (double left_, double right_) noexcept : l (left_), r (right_) {}

    double left() const noexcept { return l; }
    double right() const noexcept { return r; }
};

inline Double2 operator+ (Double2 a, Double2 b) noexcept { return { a.l + b.l, a.r + b.r }; }
inline Double2 operator- (Double2 a, Double2 b) noexcept { return { a.l - b.l, a.r - b.r }; }
inline Double2 operator* (Double2 a, Double2 b) noexcept { return { a.l * b.l, a.r * b.r }; }
inline Double2 operator/ (Double2 a, Double2 b) noexcept { return { a.l / b.l, a.r / b.r }; }
inline Mask2d operator> (Double2 a, Double2 b) noexcept { return { a.l > b.l, a.r > b.r }; }
inline Mask2d operator< (Double2 a, Double2 b) noexcept { return { a.l < b.l, a.r < b.r }; }
inline Double2 select (Mask2d m, Double2 a, Double2 b) noexcept { return { m.l ? a.l : b.l, m.r ? a.r : b.r }; }
inline Double2 abs (Double2 a) noexcept { return { std::abs (a.l), std::abs (a.r) }; }
inline Double2 sqrt (Double2 a) noexcept { return { std::sqrt (a.l), std::sqrt (a.r) }; }
inline Double2 atMost (Double2 x, Double2 b) noexcept { return { b.l < x.l ? b.l : x.l, b.r < x.r ? b.r : x.r }; }
inline Double2 atLeast (Double2 x, Double2 b) noexcept { return { b.l > x.l ? b.l : x.l, b.r > x.r ? b.r : x.r }; }

struct Float2
{
    float l = 0.0f, r = 0.0f;

    Float2() noexcept = default;
    explicit Float2 (float x) noexcept : l (x), r (x) {}
    Float2 (float left_, float right_) noexcept : l (left_), r (right_) {}

    float left() const noexcept { return l; }
    float right() const noexcept { return r; }
};

inline Float2 operator+ (Float2 a, Float2 b) noexcept { return { a.l + b.l, a.r + b.r }; }
inline Float2 operator- (Float2 a, Float2 b) noexcept { return { a.l - b.l, a.r - b.r }; }
inline Float2 operator* (Float2 a, Float2 b) noexcept { return { a.l * b.l, a.r * b.r }; }
inline Float2 operator/ (Float2 a, Float2 b) noexcept { return { a.l / b.l, a.r / b.r }; }
inline Mask2f operator> (Float2 a, Float2 b) noexcept { return { a.l > b.l, a.r > b.r }; }
inline Mask2f operator< (Float2 a, Float2 b) noexcept { return { a.l < b.l, a.r < b.r }; }
inline Float2 select (Mask2f m, Float2 a, Float2 b) noexcept { return { m.l ? a.l : b.l, m.r ? a.r : b.r }; }
inline bool any (Mask2f m) noexcept { return m.l || m.r; }
inline Float2 abs (Float2 a) noexcept { return { std::abs (a.l), std::abs (a.r) }; }
inline Float2 copySign (Float2 m, Float2 s) noexcept { return { std::copysign (m.l, s.l), std::copysign (m.r, s.r) }; }

inline Double2 toDouble (Float2 a) noexcept { return { static_cast<double> (a.l), static_cast<double> (a.r) }; }
inline Float2 toFloat (Double2 a) noexcept { return { static_cast<float> (a.l), static_cast<float> (a.r) }; }

#endif

inline Double2& operator+= (Double2& a, Double2 b) noexcept { return a = a + b; }
inline Double2& operator-= (Double2& a, Double2 b) noexcept { return a = a - b; }
inline Double2& operator*= (Double2& a, Double2 b) noexcept { return a = a * b; }
inline Float2& operator+= (Float2& a, Float2 b) noexcept { return a = a + b; }
inline Float2& operator-= (Float2& a, Float2 b) noexcept { return a = a - b; }
inline Float2& operator*= (Float2& a, Float2 b) noexcept { return a = a * b; }

inline Double2 clamp (Double2 x, Double2 lo, Double2 hi) noexcept { return atMost (atLeast (x, lo), hi); }

/** Overloads so that templated kernels accept one channel (float / double) or two. */
inline double select (bool m, double a, double b) noexcept { return m ? a : b; }
inline float select (bool m, float a, float b) noexcept { return m ? a : b; }
inline bool any (bool m) noexcept { return m; }

} // namespace oe::dsp
