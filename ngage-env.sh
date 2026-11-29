# Source this file:  . /path/to/ngagesdk/ngage-env.sh
NGAGESDK="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
export NGAGESDK
export CMAKE_TOOLCHAIN_FILE="$NGAGESDK/cmake/ngage-toolchain.cmake"
export PATH="$NGAGESDK/bin:$PATH"
[ -d "$NGAGESDK/llvm/bin" ] && export PATH="$NGAGESDK/llvm/bin:$PATH"
