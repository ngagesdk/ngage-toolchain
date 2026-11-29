/*
 * ngage/fixed.h - Q16.16 fixed-point arithmetic for the Nokia N-Gage.
 *
 * The N-Gage CPU (ARM920T, ARMv4T) has no FPU; every float/double operation
 * is a library call costing dozens to hundreds of cycles.  Q16.16 maps
 * directly onto OpenGL ES "GLfixed" and costs one or two instructions per
 * operation (SMULL is single-issue on ARMv4T).
 *
 * Literals:   NGAGE_FX(1.5) is folded to 0x18000 at compile time - no float
 *             code is generated for constant arguments.
 * C++:        ngage::fixed wraps the same representation with operators.
 */
#ifndef NGAGE_FIXED_H
#define NGAGE_FIXED_H

#ifdef __cplusplus
extern "C" {
#endif

typedef int ngage_fixed;                /* Q16.16, same as GLfixed */

#define NGAGE_FX_SHIFT   16
#define NGAGE_FX_ONE     ((ngage_fixed)0x00010000)
#define NGAGE_FX_HALF    ((ngage_fixed)0x00008000)
#define NGAGE_FX_MAX     ((ngage_fixed)0x7fffffff)
#define NGAGE_FX_MIN     ((ngage_fixed)0x80000000)
#define NGAGE_FX_PI      ((ngage_fixed)205887)       /* 3.14159265 */
#define NGAGE_FX_TWO_PI  ((ngage_fixed)411775)
#define NGAGE_FX_HALF_PI ((ngage_fixed)102944)
#define NGAGE_FX_E       ((ngage_fixed)178145)

/* compile-time conversion of a floating-point constant */
#define NGAGE_FX(x) ((ngage_fixed)((x) * 65536.0 + ((x) >= 0 ? 0.5 : -0.5)))

#define NGAGE_FX_INLINE static __inline__ __attribute__((always_inline, unused))

NGAGE_FX_INLINE ngage_fixed ngage_fx_from_int(int i) { return (ngage_fixed)((unsigned)i << NGAGE_FX_SHIFT); }
NGAGE_FX_INLINE int ngage_fx_to_int(ngage_fixed a) { return a >> NGAGE_FX_SHIFT; }           /* floor */
NGAGE_FX_INLINE int ngage_fx_round(ngage_fixed a) { return (a + NGAGE_FX_HALF) >> NGAGE_FX_SHIFT; }
NGAGE_FX_INLINE ngage_fixed ngage_fx_floor(ngage_fixed a) { return a & ~0xffff; }
NGAGE_FX_INLINE ngage_fixed ngage_fx_ceil(ngage_fixed a) { return (a + 0xffff) & ~0xffff; }
NGAGE_FX_INLINE ngage_fixed ngage_fx_frac(ngage_fixed a) { return a & 0xffff; }
NGAGE_FX_INLINE ngage_fixed ngage_fx_abs(ngage_fixed a) { return a < 0 ? -a : a; }
NGAGE_FX_INLINE ngage_fixed ngage_fx_min(ngage_fixed a, ngage_fixed b) { return a < b ? a : b; }
NGAGE_FX_INLINE ngage_fixed ngage_fx_max(ngage_fixed a, ngage_fixed b) { return a > b ? a : b; }
NGAGE_FX_INLINE ngage_fixed ngage_fx_clamp(ngage_fixed a, ngage_fixed lo, ngage_fixed hi)
{
    return a < lo ? lo : (a > hi ? hi : a);
}

/* (a*b)>>16 with a 64-bit intermediate: a single SMULL plus a shift-merge */
NGAGE_FX_INLINE ngage_fixed ngage_fx_mul(ngage_fixed a, ngage_fixed b)
{
    long long p = (long long)a * b;
    return (ngage_fixed)(p >> NGAGE_FX_SHIFT);
}

/* rounding variant */
NGAGE_FX_INLINE ngage_fixed ngage_fx_mulr(ngage_fixed a, ngage_fixed b)
{
    long long p = (long long)a * b + NGAGE_FX_HALF;
    return (ngage_fixed)(p >> NGAGE_FX_SHIFT);
}

/* a*b/c without intermediate overflow */
NGAGE_FX_INLINE ngage_fixed ngage_fx_muldiv(ngage_fixed a, ngage_fixed b, ngage_fixed c)
{
    return (ngage_fixed)(((long long)a * b) / c);
}

NGAGE_FX_INLINE ngage_fixed ngage_fx_lerp(ngage_fixed a, ngage_fixed b, ngage_fixed t)
{
    return a + ngage_fx_mul(b - a, t);
}

/* out-of-line routines (libngage_fixmath) */
ngage_fixed ngage_fx_div(ngage_fixed a, ngage_fixed b);      /* saturating a/b */
ngage_fixed ngage_fx_recip(ngage_fixed a);                    /* 1/a */
ngage_fixed ngage_fx_sqrt(ngage_fixed a);                     /* a >= 0 */
ngage_fixed ngage_fx_rsqrt(ngage_fixed a);                    /* 1/sqrt(a) */
ngage_fixed ngage_fx_sin(ngage_fixed radians);
ngage_fixed ngage_fx_cos(ngage_fixed radians);
ngage_fixed ngage_fx_tan(ngage_fixed radians);
ngage_fixed ngage_fx_atan2(ngage_fixed y, ngage_fixed x);
ngage_fixed ngage_fx_exp(ngage_fixed a);
ngage_fixed ngage_fx_log(ngage_fixed a);                      /* a > 0 */
ngage_fixed ngage_fx_pow(ngage_fixed a, ngage_fixed b);
ngage_fixed ngage_fx_hypot(ngage_fixed a, ngage_fixed b);

/* explicit run-time conversions (these DO use soft-float; avoid in hot code) */
ngage_fixed ngage_fx_from_float(float f);
float ngage_fx_to_float(ngage_fixed a);
ngage_fixed ngage_fx_from_double(double d);
double ngage_fx_to_double(ngage_fixed a);

/* text formatting without floating point: writes e.g. "-12.345" */
int ngage_fx_format(char *buf, int bufsize, ngage_fixed a, int decimals);

#ifdef __cplusplus
} /* extern "C" */

namespace ngage {

/* Q16.16 value type.  `fixed x = 1.5;` is folded at compile time when the
 * initialiser is a constant; arithmetic never touches floating point. */
class fixed {
public:
    ngage_fixed raw;

    struct raw_tag {};
    fixed() : raw(0) {}
    fixed(int i) : raw(ngage_fx_from_int(i)) {}
    fixed(long i) : raw(ngage_fx_from_int((int)i)) {}
    fixed(unsigned i) : raw(ngage_fx_from_int((int)i)) {}
    /* constant-folded for literals; for run-time values this is a soft-float conversion */
    __attribute__((always_inline)) fixed(double d) : raw(NGAGE_FX(d)) {}
    __attribute__((always_inline)) fixed(float f) : raw(NGAGE_FX(f)) {}
    fixed(ngage_fixed r, raw_tag) : raw(r) {}
    static fixed from_raw(ngage_fixed r) { return fixed(r, raw_tag()); }

    int to_int() const { return ngage_fx_to_int(raw); }
    int round() const { return ngage_fx_round(raw); }
    float to_float() const { return ngage_fx_to_float(raw); }
    explicit operator int() const { return to_int(); }

    fixed operator-() const { return from_raw(-raw); }
    fixed operator+(fixed o) const { return from_raw(raw + o.raw); }
    fixed operator-(fixed o) const { return from_raw(raw - o.raw); }
    fixed operator*(fixed o) const { return from_raw(ngage_fx_mul(raw, o.raw)); }
    fixed operator/(fixed o) const { return from_raw(ngage_fx_div(raw, o.raw)); }
    fixed operator*(int i) const { return from_raw(raw * i); }
    fixed operator/(int i) const { return from_raw(raw / i); }
    fixed operator<<(int s) const { return from_raw(raw << s); }
    fixed operator>>(int s) const { return from_raw(raw >> s); }
    fixed &operator+=(fixed o) { raw += o.raw; return *this; }
    fixed &operator-=(fixed o) { raw -= o.raw; return *this; }
    fixed &operator*=(fixed o) { raw = ngage_fx_mul(raw, o.raw); return *this; }
    fixed &operator/=(fixed o) { raw = ngage_fx_div(raw, o.raw); return *this; }
    fixed &operator*=(int i) { raw *= i; return *this; }
    fixed &operator/=(int i) { raw /= i; return *this; }
    bool operator==(fixed o) const { return raw == o.raw; }
    bool operator!=(fixed o) const { return raw != o.raw; }
    bool operator<(fixed o) const { return raw < o.raw; }
    bool operator<=(fixed o) const { return raw <= o.raw; }
    bool operator>(fixed o) const { return raw > o.raw; }
    bool operator>=(fixed o) const { return raw >= o.raw; }
};

inline fixed operator*(int i, fixed f) { return f * i; }
inline fixed abs(fixed a) { return fixed::from_raw(ngage_fx_abs(a.raw)); }
inline fixed sqrt(fixed a) { return fixed::from_raw(ngage_fx_sqrt(a.raw)); }
inline fixed sin(fixed a) { return fixed::from_raw(ngage_fx_sin(a.raw)); }
inline fixed cos(fixed a) { return fixed::from_raw(ngage_fx_cos(a.raw)); }
inline fixed tan(fixed a) { return fixed::from_raw(ngage_fx_tan(a.raw)); }
inline fixed atan2(fixed y, fixed x) { return fixed::from_raw(ngage_fx_atan2(y.raw, x.raw)); }
inline fixed exp(fixed a) { return fixed::from_raw(ngage_fx_exp(a.raw)); }
inline fixed log(fixed a) { return fixed::from_raw(ngage_fx_log(a.raw)); }
inline fixed pow(fixed a, fixed b) { return fixed::from_raw(ngage_fx_pow(a.raw, b.raw)); }
inline fixed floor(fixed a) { return fixed::from_raw(ngage_fx_floor(a.raw)); }
inline fixed ceil(fixed a) { return fixed::from_raw(ngage_fx_ceil(a.raw)); }
inline fixed lerp(fixed a, fixed b, fixed t) { return fixed::from_raw(ngage_fx_lerp(a.raw, b.raw, t.raw)); }
inline fixed min(fixed a, fixed b) { return a < b ? a : b; }
inline fixed max(fixed a, fixed b) { return a > b ? a : b; }

} /* namespace ngage */
#endif /* __cplusplus */

#endif /* NGAGE_FIXED_H */
