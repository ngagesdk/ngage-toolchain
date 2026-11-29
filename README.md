# N-Gage SDK — modern toolchain edition

A drop-in replacement for the Nokia N-Gage SDK toolchain
([ngage-toolchain](https://github.com/ngagesdk/ngage-toolchain)). Existing
projects build unchanged through `$NGAGESDK/cmake/ngage-toolchain.cmake`, but:

* **C is compiled by upstream clang** (LLVM 17+), not a patched GCC 4.6.4;
* **C++ is compiled by the original Symbian GCC 2.9x, rebuilt natively** —
  no Cygwin, exact SDK C++ ABI — or by clang if you opt in;
* **linking is ELF + ld.lld + an ELF→E32 post-linker**, no PE binutils, no PETRAN;
* **one download, no setup step**: the release package contains the SDK,
  SDL3, SDL3_mixer, the toolchain and (on Windows) LLVM and Python;
* **fixed-point arithmetic by default** (`-ffixed-point`), soft-float on request;
* Windows and Linux hosts.

## Install

Download a release package and unpack it anywhere:

| host | package |
|---|---|
| Windows x64 | `ngagesdk-windows-x64.zip` — self-contained (bundles LLVM 18 and Python 3.12) |
| Linux x64 | `ngagesdk-linux-x64.tar.xz` — self-contained (bundles LLVM 18) |

Optionally run `ngage-env.bat` (Windows) or `. ngage-env.sh` (Linux): it sets
`NGAGESDK`, `CMAKE_TOOLCHAIN_FILE` and `PATH`. `NGAGESDK` is no longer required
— the toolchain file finds its own installation — and nothing has to be added
to `PATH` for Cygwin DLLs any more.

## Build a project

Exactly as before:

```sh
cmake -G Ninja -S projects/template -B build \
      -DCMAKE_TOOLCHAIN_FILE=$NGAGESDK/cmake/ngage-toolchain.cmake \
      -DCMAKE_PREFIX_PATH=$NGAGESDK/sdk/extras/lib/cmake
cmake --build build
```

Visual Studio's CMake integration works the same way (open the project folder;
the `CMakeSettings.json` files of the examples are unchanged).

Everything the previous toolchain offered keeps working: `NGAGE`/`NGAGESDK`,
`SDK_ROOT`, `S60_SDK_ROOT`, `EPOC_PLATFORM`, `EPOC_LIB`, `EPOC_EXTRAS`; the
imported library targets (`euser`, `cone`, `NRenderer`, `3dtypes`, … — now for
every SDK library); `find_package(SDL3)` / `find_package(SDL3_mixer)`;
`-s UID1/UID2/UID3=…` link options; and the helper functions `build_resource`,
`build_aif`, `build_sis`, `pack_assets`, `build_dll`, `build_dll_ex`,
`copy_file`, `copy_file_ex`, `install_file`. `ngage-legacy-toolchain.cmake`
(everything through GCC2) is still there.

New, optional:

```cmake
set(NGAGE_CXX_BACKEND clang)          # modern C++ for game code (default: gcc2)
ngage_gcc2_sources(ui_glue.cpp)       # ...but SDK framework subclasses stay on GCC2
ngage_exe(game UID3 0x10005678 STACK 0x4000 HEAP 0x1000 0x400000)
ngage_app(HelloWorld UID3 0x10008ACE) # polymorphic .app DLL
ngage_resource(HelloWorld hello.rss UID2 0x100039CE UID3 0x10008ACE)
# -DNGAGE_FIXED_POINT=OFF            conventional floating point
```

See [docs/MIGRATION.md](docs/MIGRATION.md) for what changed in detail.

## What is in the box

```
$NGAGESDK/
  cmake/ngage-toolchain.cmake   the entry point (same name as before)
  bin/                          ngage-cc, ngage-c++, ngage-g++2, ngage-rcomp, ngage-elf2e32, ...
  sdk/sdk/6.1/                  Nokia SDK headers, ARM libraries, examples (old compilers removed)
  sdk/extras/                   SDL3 3.5 and SDL3_mixer 3.0, rebuilt with this toolchain
  sdk/tools/                    packer, genaif
  lib/                          runtime, ELF import libraries for all 510 SDK libraries,
                                converted static libraries (NRenderer, 3dtypes, egcc)
  libexec/gcc2/                 Symbian GCC 2.9x cc1/cc1plus, native build
  libexec/tools/                rcomp, bmconv, makesis, uidcrc
  projects/                     minimal, template, triangle, celeste, helloworld, fixed-console
  llvm/, python-runtime/        bundled LLVM and (Windows) Python
```

## Which compiler handles what

| code | default | why |
|---|---|---|
| C (`.c`) | clang | modern C, optimisation, fixed-point types |
| C++ (`.cpp`) | Symbian GCC 2.9x | exact SDK C++ ABI: required for classes deriving from SDK classes (`CActive`, `CCoeControl`, app framework, audio callbacks), which is what existing projects and SDL3's N-Gage backend contain |
| C++ with `NGAGE_CXX_BACKEND=clang` | clang | modern C++ in your own code; can call SDK functions, but subclassing SDK classes needs `ngage_gcc2_sources()` |

Both produce the same object format, link into one image and share the SDK's
import libraries; see [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Fixed-point by default

The ARM920T has no FPU. In the default mode clang's TR 18037 fixed-point
types (`_Accum`, `<stdfix.h>`) are enabled, `ngage_real`/`ngage::real`
(`<ngage/real.h>`) are Q16.16 (the OpenGL ES `GLfixed` format), an
integer-only maths library is linked and `-Wdouble-promotion` flags hidden
double arithmetic. `-DNGAGE_FIXED_POINT=OFF` (or `-fno-fixed-point`) builds
the same source with IEEE `float`. Plain `float`/`double` code always keeps
its exact meaning.

## Building the SDK itself

```sh
git clone <this repository> ngagesdk && cd ngagesdk
bin/ngage-setup --legacy-sources /path/to/tarballs --with-extras   # ~2 minutes
python3 tests/run_tests.py
python3 tools/make_release.py --platform linux --out dist
```

`ngage-setup` downloads the Nokia SDK and the SDK tools from GitHub, builds the
runtime, converts the SDK libraries, builds the GCC2 backend and the legacy tools
from their source tarballs (`gcc-539-2aeh-source.tar.bz2`, `rcomp_7.0.1-2`,
`bmconv_1.1.0-2`, `makesis_2.0.0-1`, `petran_1.0.0-2`) and builds SDL3 and
SDL3_mixer from pinned upstream revisions. The release workflow in
`.github/workflows/release.yml` does the same on Linux and Windows runners and
publishes both packages when a `v*` tag is pushed.

Requirements for building (not for using a release): Python 3.8+, CMake 3.19+,
Ninja, git, an LLVM release (17+), and a host C compiler (GCC/clang on Linux,
MSYS2 MinGW on Windows) for the GCC2 backend.

## Status

* All example projects, SDL3 and SDL3_mixer build; 15 automated tests pass
  (unit tests, PETRAN byte-identity, FPA thunks, fixed-point accuracy,
  end-to-end builds, CMake compatibility).
* **Not yet run on N-Gage hardware or an emulator.** Images pass structural
  verification; the next milestone is booting them on a device.
* The Windows package is produced by CI (native build on `windows-latest`).

## License

Toolchain: MIT (`LICENSE.md`). The Nokia SDK and the extras keep their own
licenses. `third_party/compiler-rt` is Apache-2.0 WITH LLVM-exception. The
GCC2 backend is GPL-2.0 (built from the Symbian GCC sources).
