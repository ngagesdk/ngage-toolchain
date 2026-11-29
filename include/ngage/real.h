/*
 * ngage/real.h - one numeric type for game code, fixed-point by default.
 *
 * The compiler driver defines __NGAGE_FIXED_POINT__ unless -fno-fixed-point
 * (or -mfloat=soft) is given.  Code written against ngage_real / ngage::real
 * then compiles to Q16.16 integer arithmetic by default and to IEEE float
 * when conventional floating point is requested - without source changes.
 *
 *   ngage_real v = NGAGE_REAL(2.5);              // C
 *   v = ngage_real_mul(v, NGAGE_REAL(0.5));
 *
 *   ngage::real v = 2.5;                         // C++
 *   v *= 0.5;
 */
#ifndef NGAGE_REAL_H
#define NGAGE_REAL_H

#include "ngage/fixed.h"

#if defined(__NGAGE_FIXED_POINT__) && !defined(NGAGE_REAL_IS_FLOAT)

typedef ngage_fixed ngage_real;
#define NGAGE_REAL_IS_FIXED 1
#define NGAGE_REAL(x)            NGAGE_FX(x)
#define ngage_real_from_int(i)   ngage_fx_from_int(i)
#define ngage_real_to_int(a)     ngage_fx_to_int(a)
#define ngage_real_mul(a, b)     ngage_fx_mul((a), (b))
#define ngage_real_div(a, b)     ngage_fx_div((a), (b))
#define ngage_real_sqrt(a)       ngage_fx_sqrt(a)
#define ngage_real_sin(a)        ngage_fx_sin(a)
#define ngage_real_cos(a)        ngage_fx_cos(a)
#define ngage_real_atan2(y, x)   ngage_fx_atan2((y), (x))
#define ngage_real_to_gl(a)      (a)                       /* GLfixed */
#define ngage_real_to_float(a)   ngage_fx_to_float(a)

#else

typedef float ngage_real;
#define NGAGE_REAL_IS_FIXED 0
#define NGAGE_REAL(x)            ((float)(x))
#define ngage_real_from_int(i)   ((float)(i))
#define ngage_real_to_int(a)     ((int)(a))
#define ngage_real_mul(a, b)     ((a) * (b))
#define ngage_real_div(a, b)     ((a) / (b))
#define ngage_real_sqrt(a)       __builtin_sqrtf(a)
#define ngage_real_sin(a)        __builtin_sinf(a)
#define ngage_real_cos(a)        __builtin_cosf(a)
#define ngage_real_atan2(y, x)   __builtin_atan2f((y), (x))
#define ngage_real_to_gl(a)      ngage_fx_from_float(a)
#define ngage_real_to_float(a)   (a)

#endif

#ifdef __cplusplus
namespace ngage {
#if NGAGE_REAL_IS_FIXED
typedef fixed real;
#else
typedef float real;
#endif
}
#endif

#endif /* NGAGE_REAL_H */
