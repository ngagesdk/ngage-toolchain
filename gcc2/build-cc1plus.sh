#!/bin/sh
# Build the Symbian GCC 2.9x C/C++ front ends (cc1, cc1plus) natively.
#
#   build-cc1plus.sh <gcc-539 tarball or extracted 'src' dir> <install prefix>
#
# Only cc1/cc1plus are needed: preprocessing is done by clang, assembly by
# llvm-mc and linking by ld.lld.  No Cygwin, no binutils 2.9.
# Tested on x86_64 Linux with GCC 13.  On Windows use MSYS2/MinGW-w64.
set -e
SRC_IN="$1"
PREFIX="$2"
[ -n "$SRC_IN" ] && [ -n "$PREFIX" ] || { echo "usage: $0 <gcc-539 src|tarball> <prefix>"; exit 1; }
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${NGAGE_GCC2_WORK:-$(mktemp -d)}
mkdir -p "$WORK" "$PREFIX"

if [ -f "$SRC_IN" ]; then
    echo "extracting $SRC_IN"
    mkdir -p "$WORK/srcroot"
    tar xf "$SRC_IN" -C "$WORK/srcroot"
    SRC="$WORK/srcroot/src"
else
    SRC="$SRC_IN"
fi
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

echo "building bundled bison (newer bisons reject the 1999 grammars)"
mkdir -p "$WORK/build/bison"
( cd "$WORK/build/bison" && CC="$HOSTCC" "$SRC/bison/configure" --host=$HOST >cfg.log 2>&1 && make >make.log 2>&1 )

echo "building libiberty"
mkdir -p "$WORK/build/libiberty"
( cd "$WORK/build/libiberty" && CC="$HOSTCC" "$SRC/libiberty/configure" --host=$HOST --target=arm-epoc-pe \
      >cfg.log 2>&1 && make >make.log 2>&1 )

echo "configuring gcc (target arm-epoc-pe)"
mkdir -p "$WORK/build/gcc"
cd "$WORK/build/gcc"
CC="$HOSTCC" "$SRC/gcc/configure" --host=$HOST --build=$HOST --target=arm-epoc-pe --prefix="$PREFIX" >cfg.log 2>&1
echo "building cc1 and cc1plus (this takes a few minutes)"
make cc1 cc1plus >make.log 2>&1 || { tail -30 make.log; exit 1; }
cp cc1$EXE cc1plus$EXE "$PREFIX/"
echo "installed: $PREFIX/cc1plus$EXE"
