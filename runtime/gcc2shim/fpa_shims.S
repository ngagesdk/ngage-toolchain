/*
 * FPA word-order shims for code compiled by the Symbian GCC 2.9x compiler.
 *
 * GCC2 for ARM stores doubles "big-word-endian" (FPA layout: the word holding
 * sign/exponent comes first, i.e. in r0 / at the lower address), whereas the
 * soft-float helpers in our runtime (compiler-rt) use the IEEE little-endian
 * layout clang generates.  The gcc2asm filter renames every call to a GCC2
 * double helper (__adddf3 -> __ngage_fpa_adddf3); these shims swap the words
 * of double arguments/results around the real helper.
 */
        .syntax unified
        .cpu    arm7tdmi
        .arm
        .text

/* SHIM name, target, swap_args(0/1/2 doubles), swap_result(0/1) */
.macro SHIM name, target, nargs, sres
        .p2align 2
        .globl  \name
        .type   \name,%function
\name:
        .if \nargs >= 1
        mov     ip, r0
        mov     r0, r1
        mov     r1, ip
        .endif
        .if \nargs >= 2
        mov     ip, r2
        mov     r2, r3
        mov     r3, ip
        .endif
        .if \sres
        push    {r4, lr}
        bl      \target
        mov     ip, r0
        mov     r0, r1
        mov     r1, ip
        pop     {r4, lr}
        bx      lr
        .else
        b       \target
        .endif
        .size   \name, . - \name
.endm

        SHIM __ngage_fpa_adddf3,     __adddf3,     2, 1
        SHIM __ngage_fpa_subdf3,     __subdf3,     2, 1
        SHIM __ngage_fpa_muldf3,     __muldf3,     2, 1
        SHIM __ngage_fpa_divdf3,     __divdf3,     2, 1
        SHIM __ngage_fpa_negdf2,     __negdf2,     1, 1
        SHIM __ngage_fpa_eqdf2,      __eqdf2,      2, 0
        SHIM __ngage_fpa_nedf2,      __nedf2,      2, 0
        SHIM __ngage_fpa_gtdf2,      __gtdf2,      2, 0
        SHIM __ngage_fpa_gedf2,      __gedf2,      2, 0
        SHIM __ngage_fpa_ltdf2,      __ltdf2,      2, 0
        SHIM __ngage_fpa_ledf2,      __ledf2,      2, 0
        SHIM __ngage_fpa_cmpdf2,     __cmpdf2,     2, 0
        SHIM __ngage_fpa_floatsidf,  __floatsidf,  0, 1
        SHIM __ngage_fpa_floatunsidf, __floatunsidf, 0, 1
        SHIM __ngage_fpa_floatdidf,  __floatdidf,  0, 1
        SHIM __ngage_fpa_fixdfsi,    __fixdfsi,    1, 0
        SHIM __ngage_fpa_fixunsdfsi, __fixunsdfsi, 1, 0
        SHIM __ngage_fpa_fixdfdi,    __fixdfdi,    1, 0
        SHIM __ngage_fpa_fixunsdfdi, __fixunsdfdi, 1, 0
        SHIM __ngage_fpa_extendsfdf2, __extendsfdf2, 0, 1
        SHIM __ngage_fpa_truncdfsf2, __truncdfsf2, 1, 0
