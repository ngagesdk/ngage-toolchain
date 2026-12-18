# Legacy sources

Building the SDK from a source checkout needs a few old, third-party sources
that this repository does not contain. `bin/ngage-setup` downloads them into
`build/legacy-sources/` on Linux (any non-Windows host), so normally there is nothing to do.
Release packages already include everything built from them. This page is for
offline builds and for maintainers.

| Component | Used for | Where to get it |
|-----------|----------|-----------------|
| Symbian GCC 2.9x, build 539 (`gcc-539-2aeh`) | `cc1`/`cc1plus`, the GCC2 C++ backend | <https://github.com/ngagesdk/gcc-539-2aeh-source> (same contents as `gcc-539-2aeh-source.tar.bz2`, SHA-256 `699e3f25859cc9ff0688306fc26c0d54bf38e17cc66f849e8f9a447511915e67`) |
| rcomp 7.0.1 | resource compiler (`.rss` to `.rsc`/`.rsg`) | `tools/rcomp-7.0.1` of [gnupoc-package](https://github.com/ngagesdk/gnupoc-package/tree/master/tools) (fork of mstorsjo/gnupoc-package) |
| bmconv 1.1.0 | bitmap converter (`.bmp` to `.mbm`) | `tools/bmconv-1.1.0-2` of gnupoc-package |
| makesis 2.0.0 | SIS installer builder | `tools/makesis-2.0.0` of gnupoc-package |
| petran 1.1.0 | only its `uidcrc` helper, which rcomp calls | `tools/petran-1.1.0` of gnupoc-package |

The repositories are set in `python/ngage/setup.py` (`GCC2_SOURCE_REPO`,
`LEGACY_TOOLS_REPO`). For an offline copy, the same four directories packed as
`rcomp_7.0.1-1.tar.gz`, `bmconv_1.1.0-2.tar.gz`, `makesis_2.0.0-1.tar.gz` and
`petran_1.1.0.tar.gz` (gnupoc-package commit `d3ddaf5`) work too. They are under the Symbian Example
Source Code license (see `License.txt` in each), not the GPL.

## Using them

Put everything in one directory:

```
legacy/
  gcc-539-2aeh-source/        git clone https://github.com/ngagesdk/gcc-539-2aeh-source
  rcomp_7.0.1-1.tar.gz        (or an unpacked rcomp-7.0.1/ directory)
  bmconv_1.1.0-2.tar.gz
  makesis_2.0.0-1.tar.gz
  petran_1.1.0.tar.gz
```

and run

```sh
bin/ngage-setup --legacy-sources legacy
```

`--legacy-sources` also accepts the original `gcc-539-2aeh-source.tar.bz2`
instead of the checkout, and unpacked tool directories instead of tarballs, so a
checkout of gnupoc-package's `tools/` directory works as-is. The sources are
copied before they are patched; your checkout is never modified.

To build only the GCC2 backend: `bin/ngage-setup --with-gcc2 legacy/gcc-539-2aeh-source`,
or `sh gcc2/build-cc1plus.sh <tarball|src dir|checkout> <install dir>`.

## Debug information

The GCC2 backend is patched (`gcc2/patch_gcc2.py`) to emit DWARF 2. `-g` on
GCC2-compiled C++ (CMake's Debug configuration) produces `.debug_*` sections in
the linked `<target>.elf` next to the E32 image, which a stock ARM gdb
(`gdb-multiarch`, `arm-none-eabi-gdb`) reads for source-level stepping. The E32
image itself is unchanged. Without an explicit `-O`, debug builds compile GCC2
code at `-O0`. CMake's Debug configuration uses `-g -O0` for C++ and `-g` with the
default `-O2` for C, since C99 `inline` code relies on inlining. Override with
`CMAKE_CXX_FLAGS_DEBUG` if stack usage at `-O0` becomes a problem.
