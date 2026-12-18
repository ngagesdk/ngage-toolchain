/*
 * __gccmain - called by the Symbian GCC 2.9x compiler at the top of main().
 *
 * GCC2 targets without an init section emit "bl __gccmain" (Symbian's name
 * for GCC's __main) as the first thing in main(), expecting it to run the
 * static constructors.  The SDK's libgcc provided it; we don't link that.
 *
 * Here constructors are already run by _E32Startup (crt0) from .init_array,
 * where gcc2asm moves GCC2's .ctors, so this must be a no-op -- running them
 * again would construct every global twice.
 */
        .syntax unified
        .cpu    arm7tdmi
        .arm
        .text
        .p2align 2
        .globl  __gccmain
        .type   __gccmain,%function
__gccmain:
        bx      lr
        .size   __gccmain, .-__gccmain
