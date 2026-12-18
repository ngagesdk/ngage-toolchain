# CMake toolchain file for the Nokia N-Gage SDK (drop-in replacement).
#   cmake -G Ninja -S <project> -B build -DCMAKE_TOOLCHAIN_FILE=$NGAGESDK/cmake/ngage-toolchain.cmake
include("${CMAKE_CURRENT_LIST_DIR}/ngage-toolchain-common.cmake")
