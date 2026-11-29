/*
 * libngage_m - C math library (float and double) for -fno-fixed-point builds.
 *
 * Transcendentals are delegated to EUSER's Math:: class (the OS math library)
 * through the import library's FPA word-order thunks, so results are the
 * platform's own double-precision ones.  Simple operations (fabs, floor,
 * ceil, copysign, ...) are done with integer bit manipulation.
 * All symbols are weak so ESTLIB or a user libm can override them.
 */
typedef unsigned int u32;
#define W __attribute__((weak))

#define MATH1(fn, sym) extern int fn(double *r, const double *a) __asm__(sym);
#define MATH2(fn, sym) extern int fn(double *r, const double *a, const double *b) __asm__(sym);
MATH1(m_sin, "_ZN4Math3SinERdRKd")
MATH1(m_cos, "_ZN4Math3CosERdRKd")
MATH1(m_tan, "_ZN4Math3TanERdRKd")
MATH1(m_asin, "_ZN4Math4ASinERdRKd")
MATH1(m_acos, "_ZN4Math4ACosERdRKd")
MATH1(m_atan, "_ZN4Math4ATanERdRKd")
MATH2(m_atan2, "_ZN4Math4ATanERdRKdS2_")
MATH1(m_sqrt, "_ZN4Math4SqrtERdRKd")
MATH1(m_exp, "_ZN4Math3ExpERdRKd")
MATH1(m_ln, "_ZN4Math2LnERdRKd")
MATH1(m_log10, "_ZN4Math3LogERdRKd")
MATH2(m_pow, "_ZN4Math3PowERdRKdS2_")
MATH2(m_mod, "_ZN4Math3ModERdRKdS2_")
MATH1(m_int, "_ZN4Math3IntERdRKd")

#define D1(name, fn) W double name(double x) { double r; fn(&r, &x); return r; } \
                    W float name##f(float x) { double r, d = x; fn(&r, &d); return (float)r; }
#define D2(name, fn) W double name(double x, double y) { double r; fn(&r, &x, &y); return r; } \
                    W float name##f(float x, float y) { double r, a = x, b = y; fn(&r, &a, &b); return (float)r; }

D1(sin, m_sin)
D1(cos, m_cos)
D1(tan, m_tan)
D1(asin, m_asin)
D1(acos, m_acos)
D1(atan, m_atan)
D1(sqrt, m_sqrt)
D1(exp, m_exp)
D1(log, m_ln)
D1(log10, m_log10)
D1(trunc, m_int)
D2(atan2, m_atan2)
D2(pow, m_pow)
D2(fmod, m_mod)

W float fabsf(float x) { union { float f; u32 u; } c; c.f = x; c.u &= 0x7fffffffu; return c.f; }
W double fabs(double x) { union { double d; u32 w[2]; } c; c.d = x; c.w[1] &= 0x7fffffffu; return c.d; }
W float copysignf(float x, float y)
{
    union { float f; u32 u; } a, b;
    a.f = x; b.f = y;
    a.u = (a.u & 0x7fffffffu) | (b.u & 0x80000000u);
    return a.f;
}
W double floor(double x) { double t = trunc(x); return (t > x) ? t - 1.0 : t; }
W double ceil(double x) { double t = trunc(x); return (t < x) ? t + 1.0 : t; }
W float floorf(float x) { float t = truncf(x); return (t > x) ? t - 1.0f : t; }
W float ceilf(float x) { float t = truncf(x); return (t < x) ? t + 1.0f : t; }
W double round(double x) { return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5); }
W float roundf(float x) { return x < 0 ? -floorf(-x + 0.5f) : floorf(x + 0.5f); }
W float hypotf(float x, float y) { return sqrtf(x * x + y * y); }
W double hypot(double x, double y) { return sqrt(x * x + y * y); }
