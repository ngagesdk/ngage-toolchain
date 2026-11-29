# ngage-llvm architecture and ABI notes

## Pipeline

```
 .c / .cpp ──clang (armv4t, -mabi=apcs-gnu, soft-float, Itanium C++)──┐
                                                                      ├─► ELF .o ─► ld.lld -T ngage.ld --emit-relocs
 .cpp --gcc2 ──clang -E──► cc1plus (GCC 2.9x) ──► gcc2asm ──► llvm-mc ┘                    │
                                                                                            ▼
 SDK .lib (PE, dlltool) ──ngage-implib──► ELF import libs ─────────────────────►  ELF executable
                                                                                            │
                                                                       ngage-elf2e32 ◄──────┘
                                                                            │
                                                                     E32 image (.exe/.app/.dll)
```

Everything after the compilers is ELF. The linker script (`runtime/ngage.ld`)
lays the program out exactly like an EKA1 E32 image, so the post-linker only
copies bytes, turns `R_ARM_ABS32` relocations into E32 relocation blocks and
gathers IAT slots into the import section. The E32 writer reproduces PETRAN's
output byte-for-byte on PETRAN's own reference images.

## Facts about the Symbian GCC2 ABI (confirmed with the original compiler)

All facts were taken from the output of the original `cc1plus` (build 539),
rebuilt natively. They are what clang code must match at the DLL boundary.

| aspect | Symbian GCC 2.9x (`arm-epoc-pe`) | clang / Itanium |
|---|---|---|
| calling convention | APCS-32, interworking | same with `-mabi=apcs-gnu` |
| small struct return | integer-like ≤ 4 bytes in r0 | same (APCS rules) |
| `long long` | low word first | same |
| `double` | **FPA order: high word first**, in registers *and* memory | IEEE order: low word first |
| name mangling | GCC v2 (`After__4UserG27TTimeIntervalMicroSeconds32`) | Itanium (`_ZN4User5AfterE27TTimeIntervalMicroSeconds32`) |
| vtable | `[offset-to-top][RTTI/0][fn0][fn1]…`, vptr points at word 0 | vptr points at fn0 |
| vptr position | after the data members of the class that introduces virtuals (offset 0 for `CBase` subclasses) | offset 0 |
| virtual destructor | one slot, `dtor(this, int __in_chrg)`; bit0 = delete, bit1 = complete object; the root base frees the memory | two slots (D1 complete, D0 deleting) |
| constructors | one symbol (`__4CFoo`) | C1 + C2 |
| `wchar_t` | 16-bit | needs `-fshort-wchar` |
| soft-float helpers | `__adddf3`… with FPA-ordered doubles, from libgcc | compiler-rt, IEEE order |

## How the gaps are bridged

**Names.** `ngage-implib` reads every SDK import library (510 libraries,
27,714 exports), demangles each GCC2 name into a type tree
(`gcc2mangle.py`), renders it as a C++ declaration in a synthetic translation
unit and lets clang mangle it (`itanium.py`). Each ordinal gets one IAT slot
and stubs under *both* names: GCC2 code and clang code import the same
ordinal. Constructors also get C2, destructors D0/D1/D2, which load the GCC2
`__in_chrg` flags (3/2/0) before jumping to the single GCC2 destructor.
Of the 27,714 exports, 26,468 are C++ names; all of them demangle and get an
Itanium alias. The other 1,246 are C names, used as-is.

EUSER also exports GCC2's whole libgcc (`__adddf3`, `__divsi3`, ...), whose
double routines use FPA word order. Those 42 names are renamed to
`__ngage_sdk<name>` in the import library, so clang code always gets
compiler-rt's IEEE routines.

**Doubles.** 84 C++ exports pass or return doubles by value, pointer or
reference (`Math::*`, `TRealX`, `TInt64::GetTReal`, `TLex::Val`, `TDes::Num`,
a few Avkon editors), plus 32 C functions in ESTLIB's `<math.h>`/`<stdlib.h>`. Their Itanium aliases
are *conversion thunks*: they swap the words of by-value doubles, swap
pointed-to doubles before and after the call (with NULL and aliasing checks),
and swap returned doubles. Static-ness and return types come from parsing the
SDK headers with clang. Two exports cannot be converted safely (a double
after an argument of unknown size); for those only the GCC2 name exists, so
misuse fails at link time instead of at run time. Variadic functions
(`printf("%f")` in ESTLIB) cannot be converted; use the fixed-point
formatter or a clang-compiled printf.

**GCC2 code and soft-float.** The `gcc2asm` filter renames GCC2's
double helpers (`__adddf3` → `__ngage_fpa_adddf3`); `libngage_gcc2` swaps
words around the compiler-rt helpers. Calls from GCC2 code to ESTLIB math
functions go to the raw (FPA) entry, `__ngage_gcc2_<name>`.

**Headers.** `ngage-sdkfix` generates a clang VFS overlay that makes the SDK
include tree case-insensitive and redirects three patched headers (all
changes guarded by `__NGAGE_MODERN__`, so GCC2 sees the originals):
`e32def.h` (IMPORT/EXPORT, `template<>`, no `__DOUBLE_WORDS_SWAPPED__` for
clang), `e32std.h` (`TTrap::Trap` is `returns_twice`, so `TRAP` is safe
under optimisation) and `e32base.h` (deprecation warning on `delete` of
`CBase` objects). C++ is compiled with `-fms-compatibility`, which accepts
the SDK's pre-standard friend injection and dependent-base lookup. Project
include directories get the same case-insensitive treatment automatically.

**Startup.** `crt0_exe.c` replaces `eexe.lib`: it runs `.init_array`,
then calls `E32Main()` (clang or GCC2 flavour) or `main()` (with a cleanup
stack installed), then atexit handlers and `.fini_array`. `crt0_dll.c`
replaces `edll.lib`. `--app` exports `NewApplication()` as ordinal 1.

## The GCC2 backend

`cc1plus` from the Symbian GCC 2.9x source (build 539) builds natively on
64-bit hosts after three small host-portability patches (`gcc2/patch_gcc2.py`):
64-bit `HOST_WIDE_INT`, and two cast-as-lvalue constructs. Preprocessing is
done by clang with GCC2's predefined macros; the assembly is translated
(COFF directives → ELF COMDAT groups, pre-UAL condition placement → UAL) and
assembled by `llvm-mc`. The instruction stream is unchanged.

## SDK example coverage

All 495 C++ sources of the SDK's `Series60Ex` and `Epoc32Ex` examples were
compiled with both backends after generating the 78 resource headers that
`rcomp` could find inputs for:

| backend | compiled | failed |
|---|---|---|
| clang (`ngage-c++ -c`) | 361 | 134 |
| GCC2 (`ngage-g++2 -c`) | 355 | 140 |

130 of clang's failures are missing project files (resource headers whose
`.rss` sits in an unusual place, shared `CommonFramework*.h` headers the
examples expect from their build system). Four are real dialect issues
(pre-standard C++ such as implicit `int`); GCC2 accepts two of them. So
clang compiles every example source it can find all headers for, except
those pre-standard constructs. Compiling is not the same as being
ABI-correct: the GUI examples derive from framework classes and belong on
the GCC2 side (see README).

## Fixed-point support

Clang's Embedded-C fixed-point extension (`-ffixed-point`) is upstream and
generates integer code. The toolchain adds:

* `<stdfix.h>` with the TR 18037 helper functions;
* `<ngage/fixed.h>` — Q16.16 C API and an `ngage::fixed` C++ class, with
  compile-time folding of constant initialisers;
* `<ngage/real.h>` — `ngage_real` switches between Q16.16 and `float` with
  `-ffixed-point` / `-fno-fixed-point`;
* `libngage_fixmath` — table-driven integer routines. Accuracy on the host
  test (absolute error): sin/cos ≤ 1.1e-4, sqrt ≤ 4e-5, atan2 ≤ 4e-5,
log ≤ 1e-4, exp ≤ 7e-5 relative; Q16.16 resolution is 1.5e-5.

A compiler cannot replace `float` with fixed-point behind the programmer's
back without changing results (range, precision, overflow), so the option
changes *the SDK's numeric type, libraries and defaults*, not the meaning of
`float`. The `samples/fixed-console` loop compiles to zero library calls in
fixed mode and eight soft-float calls per iteration with `-fno-fixed-point`.

## Static libraries from the old toolchain (`ngage-coff2elf`)

SDK static libraries compiled by GCC2 (`NRenderer.lib`, `3dtypes.a`,
`egcc.lib`, `edllstub.lib`) are converted to ELF objects at setup time;
other old PE libraries are converted on the fly when they are linked (cached
per file). Facts used, verified against the original `arm-epoc-pe`
assembler rebuilt from the same source tree:

* ARM COFF relocation entries are 14 bytes (`r_offset` follows `r_type`);
* `ARM_32` fields hold the symbol's offset plus the addend for symbols
  defined in the object, only the addend for undefined symbols;
* `ARM_26` (branch) fields always hold the standard −8 encoding;
* `.text$key` sections are linkonce; they become COMDAT groups with the same
  key the `gcc2asm` translation uses.

Differential test: every GCC2 assembly file of the SDK examples was assembled
by both the original assembler (→ PE → converter) and llvm-mc; all 36 agree on
every branch target and every relocated word. The test also exposed that
`.align 0` means 4-byte alignment in the ARM GNU assembler; `gcc2asm` translates it.

## Import stub symbols are weak

The SDK exports some functions from more than one DLL (`memset` from EUSER and
ESTLIB). dlltool import libraries had one archive member per symbol, so the
first library won. The generated ELF import libraries contain one object per
DLL; their stub symbols are weak to keep "first definition wins", and a
program's own definitions take precedence.

## Runtime additions for modern C

* `__atomic_*` / `__sync_*` for ARMv4T: aligned loads/stores and `SWP`
  directly, read-modify-write under a `SWP` lock whose waiters sleep for a tick
  instead of spinning (no priority inversion deadlock under Symbian's
  scheduler);
* `wcslen`/`wcscpy`/... (16-bit `wchar_t`, as in the old `libc_ngage`);
* `libm` (`-lm`) on top of EUSER's `Math::` routines.

## CMake integration

`cmake/ngage-toolchain.cmake` → `ngage-toolchain-common.cmake` sets the
compilers (`bin/ngage-cc`, and `bin/ngage-g++2` or `bin/ngage-c++` for C++
depending on `NGAGE_CXX_BACKEND`), keeps the previous variables, creates
imported targets for every converted library and loads `NGageHelpers.cmake`
(old and new helper functions). `Platform/NGage.cmake` keeps the old prefixes
and suffixes. On Windows the commands are small native launchers
(`tools/launcher/ngage-launch.c`) that run the bundled Python.
