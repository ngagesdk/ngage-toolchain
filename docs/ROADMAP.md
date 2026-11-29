# Roadmap

## Status (v0.1)

Done and covered by `tests/run_tests.py`:

* clang/lld/llvm-mc pipeline with ELF→E32 post-linker (PETRAN-identical writer)
* import libraries for all 510 SDK libraries with GCC2 and Itanium names,
  destructor/constructor variants and FPA double conversion thunks
* native GCC 2.9x `cc1plus` backend (64-bit Linux), `rcomp`, `bmconv`, `makesis`
* runtime: crt0, C++ ABI support, compiler-rt builtins, GCC2 FPA shims, libm
* fixed-point mode on by default, `<stdfix.h>`, `<ngage/fixed.h>`, `<ngage/real.h>`
* CMake toolchain file and helpers; case-insensitive includes for legacy projects

## Next

1. **Run on hardware / emulator.** Highest priority: boot the samples on an
   N-Gage. Start with `fixed-console` (EXE, no framework), then HelloWorld.
2. **Rebuild SDL3 for N-Gage** with this toolchain: C sources with clang,
   the `ngage` video/audio/render backends (they derive from Symbian classes)
   with `--gcc2`. This replaces `SDL3-static.lib` (PE objects from GCC 4.6.4).
3. **COFF→ELF converter** for SDK *static* libraries compiled by GCC2
   (`NRenderer.lib`, `3dtypes.a`, `egcc.lib`). Import libraries are already
   handled; static PE objects are not yet linkable. The relocation types
   are few (ARM_26, ARM_32, ARM_RVA32).
4. **Windows host builds of the GCC2 backend and legacy tools** (MSYS2 /
   MinGW-w64) and prebuilt binaries in releases. The Python parts and the
   LLVM pipeline already run on Windows.
5. **libc.** ESTLIB works for most C code, but its `printf` family expects
   FPA doubles. Port a small clang-compiled libc (picolibc) on top of EUSER.
6. **Faster soft-float.** Replace the generic compiler-rt float routines with
   ARMv4 assembly versions for the float (not double) path.

## Teaching clang the Symbian GCC2 C++ ABI

The dual-backend design keeps GCC2 for framework glue. Removing it means
adding a C++ ABI to clang. Scope, based on the facts in ARCHITECTURE.md:

| piece | work |
|---|---|
| `-fc++-abi=symbian-gcc2` switch, `TargetCXXABI::SymbianGCC2` | small |
| vtable layout: address point at the offset-to-top word (+8 to every slot), no RTTI | moderate (`VTableBuilder`, `ItaniumCXXABI` address points) |
| single destructor slot with `__in_chrg`; deletion by the root base | moderate (ctor/dtor variants, `emitVirtualObjectDelete`) |
| vptr placement after the fields of the introducing class | moderate (`RecordLayoutBuilder`) |
| GCC v2 name mangler | moderate, ~1.5k lines; `gcc2mangle.py` and the 27,714 SDK names are the test oracle |
| FPA double word order for calls into the ABI | larger: an LLVM ARM backend calling-convention change, or keep thunks |
| thunks for multiple inheritance (`__thunk_N_`) | small-moderate |

The rebuilt `cc1plus` is the oracle for a conformance suite: compile the same
class hierarchies with both compilers and compare vtables, symbol names and
call sequences. Until this lands upstream (or as a maintained patch set), the
GCC2 backend stays.

## GCC fallback

GCC 4.6.4 is no longer needed: the C side is covered by clang. If upstream
LLVM ever drops something essential, the same post-linker and import libraries
work with any ELF-producing ARM GCC (`arm-none-eabi-gcc -march=armv4t
-mabi=apcs-gnu`), because nothing in the pipeline depends on PE-COFF.
