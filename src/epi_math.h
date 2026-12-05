/*
 * Internal fixed-point maths primitives (docs/design.md, "Fixed-point arithmetic and determinism").
 *
 * Every function here except the init-time ones in double (epi_cbrt_d,
 * epi_sqrt_d, epi_exp_d, epi_sin_d and epi_gaussian_kernel_q15) is integer-only, so
 * its output is bit-identical on every target (host, ESP32, WASM). Right
 * shifts are only ever applied to unsigned values. Signed results are
 * formed by negating an unsigned magnitude, so nothing depends on
 * implementation-defined behaviour. The ones in double use only
 * IEEE-754 correctly-rounded double + − × ÷ and exact bit manipulation.
 * So they are deterministic as long as double arithmetic is evaluated in double
 * (FLT_EVAL_METHOD 0: x86-64 SSE, ARM, Xtensa soft-float, WASM; not 32-bit
 * x87) and contraction is off (-ffp-contract=off, /fp:precise). epi_fp.h
 * turns a build that breaks either condition into a compile error.
 *
 * Qn = n fractional bits. Conversions round half away from zero.
 */
#ifndef EPI_MATH_H
#define EPI_MATH_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* For per-pixel helpers called at several sites, which a compiler otherwise
 * keeps out of line. Under an interpreted WebAssembly runtime, each call costs
 * time, and so does passing its arrays through memory. */
#if defined(__GNUC__) || defined(__clang__)
#define EPI_ALWAYS_INLINE inline __attribute__((always_inline))
#elif defined(_MSC_VER)
#define EPI_ALWAYS_INLINE __forceinline
#else
#define EPI_ALWAYS_INLINE inline
#endif

/* Keeps a function out of line. */
#if defined(__GNUC__) || defined(__clang__)
#define EPI_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define EPI_NOINLINE __declspec(noinline)
#else
#define EPI_NOINLINE
#endif

/* Q16 one, and hue range in Q8 degrees. */
#define EPI_Q16_ONE 65536
#define EPI_DEG360_Q8 (360 * 256)

/*
 * x / 2^s rounded to nearest, ties away from zero. Defined for every int64
 * x (including INT64_MIN and INT64_MAX) and s in [1, 63]; s = 0 or s > 63
 * is undefined. Works on the unsigned magnitude, so the intermediate sum
 * (≤ 2^63 + 2^62) cannot overflow and no signed value is right-shifted.
 */
static inline int64_t epi_round_shift(int64_t x, unsigned s) {
    uint64_t half = UINT64_C(1) << (s - 1);
    if (x >= 0) {
        return (int64_t)(((uint64_t)x + half) >> s);
    }
    uint64_t m = UINT64_C(0) - (uint64_t)x; /* |x|, exact for INT64_MIN */
    uint64_t q = (m + half) >> s;           /* ≤ 2^62 + 1, fits int64 */
    return -(int64_t)q;
}

/* a · b / 2^16, rounded as above. A Q16 factor times a Qn value is Qn. The
 * result must fit int32. */
static inline int32_t epi_mul_q16(int32_t a, int32_t b) {
    return (int32_t)epi_round_shift((int64_t)a * b, 16);
}

/* |v| as uint32, exact for INT32_MIN. */
static inline uint32_t epi_abs32(int32_t v) {
    return v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
}

/* Tables, generated offline with exact arithmetic; see the comments in epi_math.c. */
#define EPI_CBRT_TABLE_BITS 7 /* intervals per octave = 2^7 */
#define EPI_CBRT_TABLE_LEN (3 * (1 << EPI_CBRT_TABLE_BITS) + 1)
extern const uint32_t epi_cbrt_table[EPI_CBRT_TABLE_LEN];
#define EPI_ATAN_TABLE_LEN 129
extern const uint32_t epi_atan_table[EPI_ATAN_TABLE_LEN];
extern const uint8_t epi_isqrt_seed[24];

/* Count leading zeros of a non-zero 32-bit value. */
static inline unsigned epi_clz32(uint32_t v) {
#if (defined(__GNUC__) || defined(__clang__)) && UINT_MAX == 0xFFFFFFFFu
    return (unsigned)__builtin_clz(v);
#else
    unsigned n = 0;
    if (v < 0x10000u) {
        n += 16;
        v <<= 16;
    }
    if (v < 0x1000000u) {
        n += 8;
        v <<= 8;
    }
    if (v < 0x10000000u) {
        n += 4;
        v <<= 4;
    }
    if (v < 0x40000000u) {
        n += 2;
        v <<= 2;
    }
    if (v < 0x80000000u) {
        n += 1;
    }
    return n;
#endif
}

/*
 * Signed cube root, Q16 in → Q16 out, for every int32 input.
 * cbrt(x / 2^16) · 2^16 = cbrt(|x| · 2^32), so the result magnitude is at
 * most cbrt(2^63) = 2^21. |error| ≤ max(1 LSB, 2^-16·|exact|). It is odd and
 * monotone non-decreasing by construction. cbrt(0) = 0.
 *
 * Write n = 2^e · (1 + f), f in [0, 1). Then n · 2^32 = 2^(3q + r) · (1 + f)
 * with e + 32 = 3q + r, r in {0, 1, 2}, so the result is
 * 2^q · cbrt(2^r · (1 + f)). The mantissa u = 2^r · (1 + f) is in [1, 8)
 * and is looked up in one contiguous table, epi_cbrt_table, that has 128
 * uniform intervals per octave of u (384 intervals, 385 knots):
 *   epi_cbrt_table[128·r + k] = round(cbrt(2^r · (1 + k/128)) · 2^30).
 * The first and last knots are exact (2^30 and 2^31 = cbrt(1), cbrt(8)).
 * Linear interpolation uses the 25 fraction bits below the index. Its
 * relative error is ≤ (1/128)² · (2/9) / 8 ≈ 1.7e-6 (≈ 2^-19.2). The result
 * is rounded once, from the Q30 interpolant, by a shift of 30 − q (9..20).
 *
 * Monotone by construction: the table is strictly increasing, the
 * interpolant is non-decreasing in f and never exceeds the next knot, and
 * at an octave wrap (r = 2 → 0, q → q + 1) the last knot 2^31 at shift s
 * rounds to the same value as the first knot 2^30 at shift s − 1.
 * Odd symmetry is exact because the magnitude is computed and then negated.
 */
static inline int32_t epi_cbrt_q16(int32_t x) {
    if (x == 0) {
        return 0;
    }
    uint32_t n = epi_abs32(x);
    unsigned e = 31u - epi_clz32(n);       /* n in [2^e, 2^(e+1)) */
    uint32_t frac = (n << (31u - e)) << 1; /* f as a 0.32 fraction */
    unsigned sum = e + 32u;
    unsigned r = sum % 3u;
    unsigned q = sum / 3u; /* 10..21 */
    unsigned idx = (r << EPI_CBRT_TABLE_BITS) + (frac >> (32 - EPI_CBRT_TABLE_BITS));
    uint32_t w = frac & ((UINT32_C(1) << (32 - EPI_CBRT_TABLE_BITS)) - 1u);
    uint32_t lo = epi_cbrt_table[idx];
    uint32_t d = epi_cbrt_table[idx + 1] - lo; /* < 2^22 */
    uint32_t v = lo + (uint32_t)(((uint64_t)d * w) >> (32 - EPI_CBRT_TABLE_BITS));
    unsigned s = 30u - q;                               /* 9..20 */
    uint32_t mag = (v + (UINT32_C(1) << (s - 1))) >> s; /* v ≤ 2^31: no overflow */
    return x < 0 ? -(int32_t)mag : (int32_t)mag;
}

/*
 * floor(sqrt(x)) by Newton's method from above. A seed table indexed by x's top five bits
 * (even shift) returns r0 ≥ sqrt(x), within about 8%. From any r ≥ floor(sqrt(x)),
 * r ← floor((r + floor(x/r))/2) stays ≥ floor(sqrt(x)) and converges quadratically.
 * 32 bits: after two steps, r is the floor root or one above it (checked for every
 * uint32 offline), so one correction is enough. 64 bits: the 32-bit root of x's top
 * 30 or 31 bits, plus one, shifted back, is above sqrt(x) within 2^-15. So after one
 * 64-bit step, r is at most two above the floor root. The correction multiplies rather
 * than divides, because a 64-bit division is a library call on a 32-bit target.
 */

/* floor(sqrt(x)), exact for every uint32 x (checked exhaustively). */
static inline uint32_t epi_isqrt32(uint32_t x) {
    if (x < 16u) {
        return (uint32_t)(x > 0u) + (uint32_t)(x >= 4u) + (uint32_t)(x >= 9u);
    }
    unsigned sh = (28u - epi_clz32(x)) & ~1u; /* x >> sh in [8, 32) */
    uint32_t r = (((uint32_t)epi_isqrt_seed[(x >> sh) - 8u] << (sh >> 1)) + 15u) >> 4;
    r = (r + x / r) >> 1;
    r = (r + x / r) >> 1;
    return (uint64_t)r * r > x ? r - 1u : r;
}

/* floor(sqrt(x)), exact for every uint64 x. */
static inline uint32_t epi_isqrt64(uint64_t x) {
    if (x <= UINT32_MAX) {
        return epi_isqrt32((uint32_t)x);
    }
    unsigned sh = (33u - epi_clz32((uint32_t)(x >> 32))) & ~1u; /* x >> sh in [2^30, 2^32) */
    uint64_t r = ((uint64_t)epi_isqrt32((uint32_t)(x >> sh)) + 1u) << (sh >> 1);
    r = (r + x / r) >> 1;
    if (r > UINT32_MAX) {
        r = UINT32_MAX; /* still ≥ the floor root, which is < 2^32 */
    }
    while (r * r > x) {
        r--;
    }
    return (uint32_t)r;
}

/* round(sqrt(x)) for every uint64 x (up to 2^32, so uint64): the floor root s,
 * then +1 when x − s² > s, since (s + 1/2)² = s² + s + 1/4 and x is an integer
 * (ties cannot occur). */
static inline uint64_t epi_isqrt64_round(uint64_t x) {
    uint64_t s = epi_isqrt64(x);
    return x - s * s > s ? s + 1 : s;
}

/*
 * sqrt(a² + b²) in the Q of the inputs, rounded to nearest (ties cannot
 * occur). a and b may be any int32. A result that would exceed INT32_MAX (only
 * when both magnitudes are large, e.g. a, b near ±2^31) saturates to INT32_MAX.
 *
 * It computes a² + b² ≤ 2^63 in uint64, then its rounded root.
 */
static inline int32_t epi_hypot_q(int32_t a, int32_t b) {
    uint64_t ua = epi_abs32(a);
    uint64_t ub = epi_abs32(b);
    uint64_t r = epi_isqrt64_round(ua * ua + ub * ub);
    return r > (uint64_t)INT32_MAX ? INT32_MAX : (int32_t)r;
}

/*
 * atan2(y, x) in degrees, Q8, in [0, 360·256). x and y may be any int32
 * values in any common Q (only the ratio matters). atan2(0, 0) = 0.
 * |error| ≤ 0.01° vs exact (contract: 0.05°). Exact symmetries away from
 * (0, 0), mod 360·256: h(y, x) + h(−y, x) ≡ 0, h(y, x) + h(y, −x) ≡ 180·256
 * and h(x, y) + h(y, x) ≡ 90·256 (INT32_MIN is handled by magnitude 2^31).
 *
 * Octant reduction. With mn = min(|x|, |y|) and mx = max, the base
 * angle is atan(mn / mx) in [0°, 45°]. Both are left-normalised by the same
 * shift so mx has bit 31 set. The ratio t = mn / (mx >> 16) is a 32-bit
 * division that returns Q16 (high by at most a relative 2^-15, low by at most
 * 2^-16, and clamped to 1). atan(t) in degrees is linearly interpolated from
 * epi_atan_table (129 knots, t step 1/128, Q16 degrees):
 *   epi_atan_table[i] = round(atan(i/128) · 180/π · 2^16).
 * The interpolation error is ≤ 0.65 · (1/128)² / 8 rad ≈ 0.0003°. The base angle is
 * rounded to Q8 once and then folded exactly: 90° − a if |y| > |x|,
 * 180° − a if x < 0, 360° − a if y < 0, with 360° wrapped to 0.
 */
static inline int32_t epi_atan2_deg_q8(int32_t y, int32_t x) {
    uint32_t ax = epi_abs32(x);
    uint32_t ay = epi_abs32(y);
    if ((ax | ay) == 0) {
        return 0;
    }
    int swap = ay > ax;
    uint32_t mn = swap ? ax : ay;
    uint32_t mx = swap ? ay : ax;
    unsigned sh = epi_clz32(mx);
    mx <<= sh;
    mn <<= sh;
    uint32_t t = mn / (mx >> 16); /* divisor in [2^15, 2^16) */
    uint32_t a16;
    if (t >= 65536u) {
        a16 = epi_atan_table[EPI_ATAN_TABLE_LEN - 1];
    } else {
        uint32_t i = t >> 9;
        uint32_t w = t & 511u;
        uint32_t lo = epi_atan_table[i];
        a16 = lo + (((epi_atan_table[i + 1] - lo) * w + 256u) >> 9);
    }
    int32_t a = (int32_t)((a16 + 128u) >> 8); /* Q8, [0, 45·256] */
    if (swap) {
        a = 90 * 256 - a;
    }
    if (x < 0) {
        a = 180 * 256 - a;
    }
    if (y < 0) {
        a = EPI_DEG360_Q8 - a;
    }
    if (a >= EPI_DEG360_Q8) {
        a -= EPI_DEG360_Q8;
    }
    return a;
}

/*
 * smoothstep: t = clip((x − lo) / (hi − lo), 0, 1), result 3t² − 2t³ in
 * Q16. x, lo and hi are in any common scale (any int32; differences are
 * computed in 64 bits). Exactly 0 for x ≤ lo and 65536 for x ≥ hi, with
 * |error| ≤ 1 LSB in between. Requires lo < hi. If lo ≥ hi, the result is a
 * step: 0 for x ≤ lo, otherwise 65536.
 *
 * t = (x − lo)/(hi − lo) in Q30 (rounded 64-bit division;
 * numerator < 2^62), t² and t³ in Q30 with rounding, s = 3t² − 2t³ in Q30
 * (≥ t² ≥ 0 since t ≤ 1), then one rounding to Q16. Intermediate error is
 * ≈ 2^-28, so the result is within 0.5 + 2^-12 LSB.
 */
static inline int32_t epi_smoothstep_q16(int32_t x, int32_t lo, int32_t hi) {
    if (x <= lo) {
        return 0;
    }
    if (x >= hi) {
        return EPI_Q16_ONE;
    }
    uint64_t num = (uint64_t)((int64_t)x - (int64_t)lo);  /* 0 < num < den */
    uint64_t den = (uint64_t)((int64_t)hi - (int64_t)lo); /* < 2^32 */
    uint64_t t;                                           /* ≤ 2^30 */
    if (den < (UINT64_C(1) << 16)) {
        /* The same quotient in 32 bits: with 2^30 = q·den + r it is
         * num·q + (num·r + den/2)/den, where num·q < 2^30 and
         * num·r + den/2 < den² + den < 2^32. */
        uint32_t d = (uint32_t)den;
        uint32_t n = (uint32_t)num;
        uint32_t q = (UINT32_C(1) << 30) / d;
        uint32_t r = (UINT32_C(1) << 30) - q * d;
        t = n * q + (n * r + (d >> 1)) / d;
    } else {
        t = ((num << 30) + (den >> 1)) / den;
    }
    uint64_t half = UINT64_C(1) << 29;
    uint64_t t2 = (t * t + half) >> 30;
    uint64_t t3 = (t2 * t + half) >> 30;
    uint64_t s = 3u * t2 - 2u * t3;
    return (int32_t)((s + (UINT64_C(1) << 13)) >> 14);
}

/*
 * Init-time cube root in double, without libm: + − × ÷ and exact
 * exponent/bit manipulation only. Domain: +0 (returned unchanged) and
 * 2^-16 ≤ x < 2, which holds every value reaching it: level_y / 65536
 * (0 or at least 2^-16, at most 1), epi_lab_f_d's t (above (6/29)³, up to about
 * 1.00003 at the tone table's top slope sample) and a colour ink's cone
 * responses (src/epi_colour_panel.c rejects inks outside it). The result is
 * unspecified elsewhere. Newton iterations followed by one correction step whose
 * residual is computed exactly (Dekker two-product), so the result is the
 * correctly rounded cube root except possibly in near-halfway cases.
 */
double epi_cbrt_d(double x);

/*
 * Init-time square root in double, without libm, under the same rules as
 * epi_cbrt_d. Domain: +0 (returned unchanged) and positive normal x. The result
 * is unspecified elsewhere. Newton iterations followed by one correction step
 * whose residual is computed exactly (Dekker two-product), so the result is
 * within 1 ulp and correctly rounded except possibly in near-halfway cases.
 */
double epi_sqrt_d(double x);

/*
 * Init-time exp in double, without libm, under the same rules as
 * epi_cbrt_d (+ − × ÷ and exact power-of-two scaling only). Domain: finite
 * x ≤ 0, including −0 (epi_gaussian_kernel_q15's −i²/2σ²). It is undefined
 * elsewhere. The result is within 1 ulp of the exact value wherever it is
 * normal. x < −746 returns +0. Results in the subnormal range are rounded
 * twice, and are still within 1 subnormal ulp.
 */
double epi_exp_d(double x);

/*
 * Init-time sin in double, without libm, under the same rules as
 * epi_cbrt_d. Computes sin(x) for |x| ≤ 2^19·π/2 (≈ 8.2e5) with |error| < 1
 * ulp. It uses fdlibm's medium argument reduction by π/2 (three-part
 * Cody–Waite) and its kernel polynomials. It is odd: sin(−x) = −sin(x)
 * exactly, and sin(±0) = ±0. Outside the domain (or for NaN / ±inf) the
 * result is NaN.
 */
double epi_sin_d(double x);

/*
 * Init-time Gaussian detail kernel for sigma in (0, 10.5]: exp(−i²/2σ²),
 * i = −r..r, r = ⌈3σ⌉ ≤ 32, normalised and rounded to Q15 (half away from zero).
 * The residual is added to the centre tap, so the sum is exactly 2^15. Writes
 * the 2r + 1 taps and returns r.
 */
int epi_gaussian_kernel_q15(float sigma, uint16_t* taps);

/* p rounded up to a multiple of a. */
static inline void* epi_align_ptr(void* p, size_t a) {
    return (uint8_t*)p + (a - (uintptr_t)p % a) % a;
}

/* What max_align_t covers; MSVC's C mode does not define it. */
typedef union {
    long long ll;
    long double ld;
    void* p;
} ws_align_t;

#define EPI_WS_ALIGN ((size_t)_Alignof(ws_align_t))

/* n rounded up to a multiple of EPI_WS_ALIGN. */
static inline size_t epi_align_up(size_t n) {
    return (n + EPI_WS_ALIGN - 1) & ~(EPI_WS_ALIGN - 1);
}

/* Exact bit access to a double (the bit pattern as uint64, and back). */
static inline uint64_t epi_dbits(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

static inline double epi_dfrom(uint64_t u) {
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

/* x saturated to the int32 range. */
static inline int32_t epi_sat_i32(int64_t x) {
    return (int32_t)(x > INT32_MAX ? INT32_MAX : (x < INT32_MIN ? INT32_MIN : x));
}

/* a · b of two int32 triples, exact in int64 (Q is the sum of the inputs'). */
static inline int64_t epi_dot3(const int32_t a[3], const int32_t b[3]) {
    return (int64_t)a[0] * b[0] + (int64_t)a[1] * b[1] + (int64_t)a[2] * b[2];
}

/* m (Q16) · x (Qn) → Qn, rounded once per row and saturated to int32. */
static inline void epi_mat3_q16(const int32_t m[3][3], const int32_t x[3], int32_t out[3]) {
    for (int r = 0; r < 3; r++) {
        out[r] = epi_sat_i32(epi_round_shift(epi_dot3(m[r], x), 16));
    }
}

#endif /* EPI_MATH_H */
