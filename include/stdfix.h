/*
 * stdfix.h - ISO/IEC TR 18037 (Embedded C) fixed-point types.
 *
 * Available when the driver passes -ffixed-point (the default for the
 * N-Gage toolchain).  clang lowers _Fract/_Accum arithmetic to integer
 * instructions.  On ARM: short _Accum s8.7, _Accum s16.15, long _Accum s32.31;
 * _Fract s.15, long _Fract s.31.
 */
#ifndef _NGAGE_STDFIX_H
#define _NGAGE_STDFIX_H

#if !defined(__clang__)
#error "stdfix.h requires clang with -ffixed-point"
#endif

#define fract _Fract
#define accum _Accum
#define sat   _Sat

/* clang's default layouts (no padding bits) */
#define SFRACT_FBIT  7
#define FRACT_FBIT   15
#define LFRACT_FBIT  31
#define SACCUM_FBIT  7
#define ACCUM_FBIT   15
#define LACCUM_FBIT  31
#define SACCUM_IBIT  8
#define ACCUM_IBIT   16
#define LACCUM_IBIT  32

typedef short int_hk_t;
typedef int int_k_t;
typedef long long int_lk_t;
typedef short int_r_t;
typedef int int_lr_t;

#define __NGAGE_FX_BITS(name, T, IT)                                   \
    static __inline__ IT bits##name(T x) { union { T f; IT i; } u; u.f = x; return u.i; } \
    static __inline__ T name##bits(IT i) { union { T f; IT i; } u; u.i = i; return u.f; }

__NGAGE_FX_BITS(hk, short _Accum, short)
__NGAGE_FX_BITS(k, _Accum, int)
__NGAGE_FX_BITS(lk, long _Accum, long long)
__NGAGE_FX_BITS(r, _Fract, short)
__NGAGE_FX_BITS(lr, long _Fract, int)

static __inline__ short _Accum abshk(short _Accum x) { return x < 0 ? -x : x; }
static __inline__ _Accum absk(_Accum x) { return x < 0 ? -x : x; }
static __inline__ long _Accum abslk(long _Accum x) { return x < 0 ? -x : x; }
static __inline__ _Fract absr(_Fract x) { return x < 0 ? -x : x; }

/* round to n fractional bits */
static __inline__ _Accum roundk(_Accum x, int n)
{
    int b = bitsk(x), s = ACCUM_FBIT - n;
    if (s <= 0) return x;
    return kbits((b + (1 << (s - 1))) & ~((1 << s) - 1));
}

/* conversion to the Q16.16 representation used by GLfixed / ngage_fixed */
static __inline__ int ngage_k_to_fx(_Accum x) { return bitsk(x) << (16 - ACCUM_FBIT); }
static __inline__ _Accum ngage_fx_to_k(int fx) { return kbits(fx >> (16 - ACCUM_FBIT)); }

#endif /* _NGAGE_STDFIX_H */
