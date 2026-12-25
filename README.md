[![N-Gage SDK.](https://raw.githubusercontent.com/ngagesdk/ngage-toolchain/master/media/ngagesdk-readme-header.png)](https://raw.githubusercontent.com/ngagesdk/ngage-toolchain/master/media/ngagesdk-header-2x-white.png?raw=true "N-Gage SDK.")

# ngage-toolchain

[![Release](https://github.com/ngagesdk/ngage-toolchain/actions/workflows/release.yml/badge.svg)](https://github.com/ngagesdk/ngage-toolchain/actions/workflows/release.yml)

A modern C/C++ homebrew toolchain for the Nokia N-Gage.

Existing projects build unchanged, but under the hood:

* C is compiled by upstream clang (LLVM 17+).
* C++ is compiled by the original Symbian GCC 2.9x, rebuilt natively (no
  Cygwin), or by clang if you opt in.
* Linking uses ld.lld and an ELF to E32 post-linker.
* One download, no setup step: SDK, SDL3, SDL3_mixer, LLVM and (on Windows)
  Python are included.
* Fixed-point arithmetic by default.
* Application icons from PNG (`ngage-png2mbm`, `build_mbm()`), no
  hand-made BMP pairs.
* Runs on Windows and Linux.
* Deploy and run on the phone over Bluetooth (`ngage-link`).

## Install

Download a release package and unpack it anywhere:

* Windows x64: `ngagesdk-windows-x64.zip`
* Linux x64: `ngagesdk-linux-x64.tar.xz`

Optionally run `ngage-env.bat` (Windows) or `. ngage-env.sh` (Linux) to set
`NGAGESDK`, `CMAKE_TOOLCHAIN_FILE` and `PATH`.

## Build a project

```sh
cmake -G Ninja -S projects/template -B build \
      -DCMAKE_TOOLCHAIN_FILE=$NGAGESDK/cmake/ngage-toolchain.cmake \
      -DCMAKE_PREFIX_PATH=$NGAGESDK/sdk/extras/lib/cmake
cmake --build build
```

Visual Studio's CMake integration works too: just open the project folder.

All variables, library targets and helper functions of the previous toolchain
still work. To use clang for your own C++ code:

```cmake
set(NGAGE_CXX_BACKEND clang)
ngage_gcc2_sources(ui_glue.cpp)  # code that subclasses SDK classes stays on GCC2
```

Pass `-DNGAGE_FIXED_POINT=OFF` for conventional floating point.

## Run on a real N-Gage

```sh
ngage-link setup                          # once: pair and install the agent on the phone
cmake --build build --target template-run # build, copy over Bluetooth, start, report the exit
```

See [docs/NGAGE-LINK.md](docs/NGAGE-LINK.md).

See [docs/MIGRATION.md](docs/MIGRATION.md) and
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for details.

## Building the SDK itself

```sh
git clone https://github.com/ngagesdk/ngage-toolchain.git ngagesdk && cd ngagesdk
bin/ngage-setup
python3 tests/run_tests.py
python3 tools/make_release.py --platform linux --out dist
```

Requirements: Python 3.8+, CMake 3.19+, Ninja, git, LLVM 17+ and a host C
compiler (GCC/clang on Linux; Visual Studio C++ Build Tools with the Windows SDK,
or MSYS2 MinGW, for the Windows host tools). The emulator also needs Visual Studio
C++ Build Tools and the Windows SDK.

On Windows, `ngage-setup` downloads LLVM 23.1.7 (about 1 GB) into `llvm/`
when no full LLVM is found, and upgrades an older bundled LLVM on subsequent
online runs. The previous installation is preserved in an `llvm-backup-*`
folder. The official LLVM installer lacks `llvm-mc`, so it cannot be used;
`--llvm-bin DIR` or `NGAGE_LLVM_BIN` selects another full LLVM without updating it.
Offline runs keep the existing version.

`ngage-setup` downloads everything it needs: the N-Gage SDK, the GCC 2.9x
source ([ngagesdk/gcc-539-2aeh-source](https://github.com/ngagesdk/gcc-539-2aeh-source)),
the rcomp, bmconv, makesis and petran sources, SDL3 and ngage-emu. It builds the GCC2
backend and these tools natively. Emulator source is fetched into a managed
checkout and updated using `git pull --ff-only` on subsequent setup runs; local
changes are never overwritten. For development, `--ngage-emu-source DIR` uses
a local checkout without updating it; `setup.cmd` accepts the same path via
`NGAGE_EMU_SOURCE`. Offline, pass `--offline --legacy-sources DIR` and either
have the emulator source and its dependencies cached or add `--no-emu` (see
[docs/LEGACY-SOURCES.md](docs/LEGACY-SOURCES.md)). The emulator is built with
the configured LLVM Clang. On Windows, it also needs Visual Studio C++ Build
Tools and the Windows SDK; setup initializes their environment itself. The
SDK's own compiler and tool binaries are used for GCC2 unless built in MSYS2.
The emulator also requires a separately installed phone firmware.

Debug builds (`-DCMAKE_BUILD_TYPE=Debug`, Visual Studio's default) carry DWARF 2
for both clang and GCC2 code in `<target>.elf`, readable by `gdb-multiarch` or
`arm-none-eabi-gdb`.

## Status

All example projects, SDL3 and SDL3_mixer build and the automated tests pass.
The images have not been run on N-Gage hardware or an emulator yet.

## License

The toolchain is MIT licensed (`LICENSE.md`). The Nokia SDK and the extras
keep their own licenses. `third_party/compiler-rt` is Apache-2.0 WITH
LLVM-exception. The GCC2 backend is GPL-2.0.
