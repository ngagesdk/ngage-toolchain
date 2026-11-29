# Source this file:  . /path/to/ngagesdk/ngage-env.sh
NGAGESDK="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
export NGAGESDK
export CMAKE_TOOLCHAIN_FILE="$NGAGESDK/cmake/ngage-toolchain.cmake"
export PATH="$NGAGESDK/bin:$PATH"
if [ -d "$NGAGESDK/llvm/bin" ]; then
  export PATH="$NGAGESDK/llvm/bin:$PATH"
fi
:
