# Migrating from the previous ngage-toolchain

Short version: unpack the release, point `CMAKE_TOOLCHAIN_FILE` at
`$NGAGESDK/cmake/ngage-toolchain.cmake` as before, rebuild. The example projects
and SDL3 build without changes.

## What stays the same

| | |
|---|---|
| entry point | `$NGAGESDK/cmake/ngage-toolchain.cmake` (and `ngage-legacy-toolchain.cmake`) |
| variables | `NGAGE`, `NGAGESDK`, `SDK_ROOT`, `S60_SDK_ROOT`, `EPOC_PLATFORM`, `EPOC_LIB`, `EPOC_EXTRAS` |
| layout | `sdk/sdk/6.1`, `sdk/extras`, `sdk/tools`, `projects/` |
| library targets | `euser`, `estlib`, `cone`, `ws32`, `fbscli`, `bitgdi`, `NRenderer`, `3dtypes`, … (now every SDK library) |
| SDL | `find_package(SDL3)`, `find_package(SDL3_mixer)`, targets `SDL3::SDL3`, `SDL3_mixer::SDL3_mixer` |
| link options | `-s UID1=…`, `-s UID2=…`, `-s UID3=…`, `-s STACK_SIZE=…`, `-s MAIN_COMPAT=0` |
| helpers | `build_resource`, `build_aif`, `build_sis`, `pack_assets`, `build_dll`, `build_dll_ex`, `copy_file`, `copy_file_ex`, `install_file` |
| suffixes | `.exe`, `.lib` for static libraries, `.dll` |
| entry | `main()` (via the built-in startup code) or `E32Main()` |

## What changes

* **No setup step and no `PATH` changes.** The previous `setup.cmake` fetched
  three repositories with CMake's FetchContent and required the Cygwin and
  MinGW DLL directories on `PATH`. Release packages are complete; `setup/` is
  kept only for source checkouts. `NGAGESDK` is optional.
* **C compiler: clang instead of GCC 4.6.4.** Old code that relied on GCC
  leniency still compiles: implicit declarations, int/pointer conversions and
  missing return values are warnings, as before. Clang emits more warnings in
  general; `-w` silences them.
* **C++ compiler: the same GCC 2.9x, natively built.** Same code generation.
  Preprocessing now runs through clang, which is stricter about a few things
  GCC 2.9x's preprocessor accepted; the SDK headers are handled.
* **`-O2` stays in the default flags**, as before (`CMAKE_BUILD_TYPE` may add more).
* **Static libraries** of your own are ELF archives named `*.lib`. Old PE
  `.lib` files (built with the previous toolchain or third-party) are converted
  automatically when linked: import libraries become ELF import libraries,
  static libraries are converted object by object. Rebuilding them is better.
* **Floating point.** Fixed-point mode is on by default; it only changes
  `ngage_real` and adds `-ffixed-point` and `-Wdouble-promotion`. If you
  see new `-Wdouble-promotion` warnings, they mark real soft-float costs.
  `-DNGAGE_FIXED_POINT=OFF` turns the mode off.
* **`double` and the SDK.** clang stores doubles in IEEE order, the SDK's DLLs
  in the old FPA order. Calls to the SDK's double functions (`Math::*`,
  ESTLIB's `sin`, `strtod`, …) are converted automatically. ESTLIB's
  `printf("%f")` cannot be (variadic) and prints wrong values from clang
  code; use `SDL_snprintf` or `ngage_fx_format()`.
* **`build_dll` exports** every global function of the library (or the
  `EXPORTS` of a `.def` file with `build_dll_ex`) and writes `<name>.lib`, an
  import library for other projects.
* **The old `libgcc`, `libgcc_ngage`, `libc_ngage`, `eexe.lib`, `edll.lib`
  and `ngagesdk_entry.o`** are provided by the new runtime; referencing them
  is harmless.

## Application icons from PNG

The AIF icon file no longer has to be four BMPs in bmconv's exact format.
`ngage-png2mbm` turns PNGs with an alpha channel into the `.mbm` that
`genaif` reads: per PNG a 24-bit colour bitmap and an 8-bit mask made from
the alpha channel, in the order given. Draw one PNG per icon size:

```cmake
build_mbm(${CMAKE_CURRENT_SOURCE_DIR}/res kagekero icon42x29.png icon44x44.png)
build_aif(${CMAKE_CURRENT_SOURCE_DIR}/res kagekero 0x1badc0de)
```

`build_mbm()` writes `res/kagekero.mbm` next to the `.aifspec` and the AIF is
built after it. With a single larger PNG, `FIT 42x29 44x44` scales it down to
both sizes (fine for photos, softer than hand-drawn pixel art). On the command
line: `ngage-png2mbm -o kagekero.mbm icon42x29.png icon44x44.png`. For the
same images the output is byte-identical to bmconv's.

## Removed from the package

The Cygwin GCC 2.95 (`sdk/sdk/6.1/Shared/EPOC32/gcc`), GCC 4.6.4
(`Shared/EPOC32/ngagesdk/bin`, `lib`) and the emulator libraries
(`Release/wins`, `Release/winc`) are not shipped. `make_release.py
--full-sdk` keeps them.
