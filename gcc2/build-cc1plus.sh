#!/bin/sh
# Build the Symbian GCC 2.9x C/C++ front ends (cc1, cc1plus) natively.
#
#   build-cc1plus.sh <gcc-539 tarball, extracted 'src' dir or checkout> <install prefix>
#
# Only cc1/cc1plus are needed: preprocessing is done by clang, assembly by
# llvm-mc and linking by ld.lld.  No Cygwin, no binutils 2.9.
# Tested on x86_64 Linux with GCC 13.  On Windows use MSYS2/MinGW-w64.
set -e
SRC_IN="$1"
PREFIX="$2"
[ -n "$SRC_IN" ] && [ -n "$PREFIX" ] || { echo "usage: $0 <gcc-539 src|checkout|tarball> <prefix>"; exit 1; }
HERE=$(cd "$(dirname "$0")" && pwd)
if [ -n "$NGAGE_GCC2_WORK" ]; then
    WORK=$NGAGE_GCC2_WORK
else
    WORK=$(mktemp -d)
    trap 'rm -rf "$WORK"' EXIT
fi
mkdir -p "$WORK" "$PREFIX"
PREFIX=$(cd "$PREFIX" && pwd)   # the build below changes directory

# Accept a tarball, an extracted 'src' directory, or a checkout that contains
# 'src' (github.com/ngagesdk/gcc-539-2aeh-source).  Directories are copied, so
# the patches below never modify the caller's tree.
rm -rf "$WORK/srcroot"
mkdir -p "$WORK/srcroot"
if [ -f "$SRC_IN" ]; then
    echo "extracting $SRC_IN"
    tar xf "$SRC_IN" -C "$WORK/srcroot"
else
    [ -f "$SRC_IN/src/gcc/cp/class.c" ] && SRC_IN="$SRC_IN/src"
    [ -f "$SRC_IN/gcc/cp/class.c" ] || { echo "not a gcc-539 source tree: $SRC_IN"; exit 1; }
    echo "copying $SRC_IN"
    cp -R "$SRC_IN" "$WORK/srcroot/src"
fi
SRC="$WORK/srcroot/src"
[ -f "$SRC/gcc/cp/class.c" ] || { echo "not a gcc-539 source tree: $SRC"; exit 1; }

python3 "$HERE/patch_gcc2.py" "$SRC"

HOSTCC="${CC:-gcc} -std=gnu89 -fcommon -w -O1 -fno-strict-aliasing"
EXE=
case "$(uname -s)" in
  MINGW*|MSYS*)
    # MSYS2 MINGW32 shell: native 32-bit Windows compiler (GCC 2.9x needs
    # sizeof(long) == sizeof(void *), which 64-bit Windows does not provide)
    HOST=i686-pc-mingw32
    EXE=.exe
    HOSTCC="$HOSTCC -D__USE_MINGW_ANSI_STDIO=0"
    ;;
  *)
    HOST=i686-pc-linux-gnu   # host *configuration*; 64-bit handled by the xm-i386.h patch
    ;;
esac

# run a build step quietly; on failure show where and the end of its log
step() {
    log=$1; shift
    "$@" >"$log" 2>&1 || { echo "FAILED: $* (in $(pwd))"; tail -40 "$log"; exit 1; }
}

echo "building bundled bison (newer bisons reject the 1999 grammars)"
mkdir -p "$WORK/build/bison" && cd "$WORK/build/bison"
step cfg.log env CC="$HOSTCC" "$SRC/bison/configure" --host=$HOST
step make.log make

echo "building libiberty"
mkdir -p "$WORK/build/libiberty" && cd "$WORK/build/libiberty"
step cfg.log env CC="$HOSTCC" "$SRC/libiberty/configure" --host=$HOST --target=arm-epoc-pe
step make.log make

echo "configuring gcc (target arm-epoc-pe)"
mkdir -p "$WORK/build/gcc" && cd "$WORK/build/gcc"
step cfg.log env CC="$HOSTCC" "$SRC/gcc/configure" --host=$HOST --build=$HOST --target=arm-epoc-pe --prefix="$PREFIX"
echo "building cc1 and cc1plus (this takes a few minutes)"
# the make targets carry the host's executable suffix (cc1.exe on Windows)
step make.log make cc1$EXE cc1plus$EXE
cp cc1$EXE cc1plus$EXE "$PREFIX/"
rm -f "$PREFIX/cygwin1.dll"   # left over from the SDK's Cygwin backend, if it was installed here
echo "installed: $PREFIX/cc1plus$EXE"
