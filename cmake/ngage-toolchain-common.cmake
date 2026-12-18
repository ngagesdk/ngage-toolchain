# ngage-toolchain-common.cmake -- shared part of the N-Gage SDK CMake toolchain.
#
# Drop-in replacement for the previous ngage-toolchain: same entry points,
# variables, imported targets and helper functions, but the compilers are
# upstream clang/lld (C, and C++ when NGAGE_CXX_BACKEND=clang) and the
# natively rebuilt Symbian GCC 2.9x backend (C++ by default), with an
# ELF -> E32 post-linker.  No Cygwin, no PE binutils, no PETRAN.
cmake_minimum_required(VERSION 3.19)

set(NGAGE 1)
set(NGAGESDK 1)

set(CMAKE_SYSTEM_NAME NGage)
set(CMAKE_SYSTEM_PROCESSOR ARMV4)
set(CMAKE_SYSTEM_VERSION 6.1)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)

list(INSERT CMAKE_MODULE_PATH 0 "${CMAKE_CURRENT_LIST_DIR}")

# $NGAGESDK: environment variable as before; defaults to the directory that
# contains this file, so the variable is optional now.
if(DEFINED ENV{NGAGESDK})
  file(TO_CMAKE_PATH "$ENV{NGAGESDK}" NGAGESDK_ROOT)
else()
  get_filename_component(NGAGESDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
  set(ENV{NGAGESDK} "${NGAGESDK_ROOT}")
endif()
list(APPEND CMAKE_MODULE_PATH "${NGAGESDK_ROOT}/cmake")
# Settings that try_compile() projects need as well
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES NGAGESDK_ROOT NGAGE_CXX_BACKEND NGAGE_FIXED_POINT NGAGE_LEGACY)

# Same variables as the previous toolchain
set(SDK_ROOT      "${NGAGESDK_ROOT}/sdk")
set(S60_SDK_ROOT  "${SDK_ROOT}/sdk/6.1")
set(EPOC_PLATFORM "${S60_SDK_ROOT}/Shared/EPOC32")
set(EPOC_LIB      "${S60_SDK_ROOT}/Series60/Epoc32/Release/armi/urel")
set(EPOC_EXTRAS   "${SDK_ROOT}/extras")
set(NGAGE_TOOLCHAIN_LIB "${NGAGESDK_ROOT}/lib")

if(NOT EXISTS "${S60_SDK_ROOT}/Series60/Epoc32/Include/e32std.h")
  message(FATAL_ERROR "N-Gage SDK not found at ${S60_SDK_ROOT}. "
                      "Use a release package or run '${NGAGESDK_ROOT}/bin/ngage-setup'.")
endif()

if(CMAKE_HOST_WIN32)
  set(_ngage_x ".exe")
else()
  set(_ngage_x "")
endif()
set(NGAGE_CC    "${NGAGESDK_ROOT}/bin/ngage-cc${_ngage_x}")
set(NGAGE_CXX   "${NGAGESDK_ROOT}/bin/ngage-c++${_ngage_x}")
set(NGAGE_GCC2  "${NGAGESDK_ROOT}/bin/ngage-g++2${_ngage_x}")
set(NGAGE_GCC2C "${NGAGESDK_ROOT}/bin/ngage-gcc2${_ngage_x}")
set(NGAGE_RCOMP "${NGAGESDK_ROOT}/bin/ngage-rcomp${_ngage_x}")
set(NGAGE_PNG2MBM "${NGAGESDK_ROOT}/bin/ngage-png2mbm${_ngage_x}")
set(NGAGE_LINK  "${NGAGESDK_ROOT}/bin/ngage-link${_ngage_x}")

# --- options ------------------------------------------------------------------
# C++ backend: "gcc2" (default) compiles C++ with the original Symbian compiler
# and is fully compatible with code that derives from SDK classes (all existing
# projects, SDL3).  "clang" uses modern C++ (Itanium ABI inside the program;
# framework glue then needs ngage_gcc2_sources()).
set(NGAGE_CXX_BACKEND "gcc2" CACHE STRING "C++ compiler backend: gcc2 or clang")
set_property(CACHE NGAGE_CXX_BACKEND PROPERTY STRINGS gcc2 clang)
option(NGAGE_FIXED_POINT "Favour fixed-point arithmetic (-ffixed-point)" ON)
option(NGAGE_LINK_TARGETS "Add <target>-run and <target>-deploy targets (ngage-link, Bluetooth)" ON)

if(NGAGE_LEGACY)
  set(CMAKE_C_COMPILER "${NGAGE_GCC2C}")
else()
  set(CMAKE_C_COMPILER "${NGAGE_CC}")
endif()
if(NGAGE_CXX_BACKEND STREQUAL "clang")
  set(CMAKE_CXX_COMPILER "${NGAGE_CXX}")
else()
  set(CMAKE_CXX_COMPILER "${NGAGE_GCC2}")
  # cc1plus cannot produce CMake's compiler-identification binary
  set(CMAKE_CXX_COMPILER_ID_RUN TRUE)
  set(CMAKE_CXX_COMPILER_FORCED TRUE)
  set(CMAKE_CXX_COMPILER_WORKS TRUE)
  set(CMAKE_CXX_COMPILER_ID GNU)
  set(CMAKE_CXX_COMPILER_VERSION 2.9.0)
  set(CMAKE_CXX_STANDARD_COMPUTED_DEFAULT 98)
endif()
if(NGAGE_LEGACY)
  set(CMAKE_C_COMPILER_ID_RUN TRUE)
  set(CMAKE_C_COMPILER_FORCED TRUE)
  set(CMAKE_C_COMPILER_WORKS TRUE)
  set(CMAKE_C_COMPILER_ID GNU)
  set(CMAKE_C_COMPILER_VERSION 2.9.0)
endif()
set(CMAKE_ASM_COMPILER "${NGAGE_CC}")

# Programs are complete E32 images; checks only need to compile.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(_ngage_llvm_hints "${NGAGESDK_ROOT}/llvm/bin")
if(DEFINED ENV{NGAGE_LLVM_BIN})
  list(APPEND _ngage_llvm_hints "$ENV{NGAGE_LLVM_BIN}")
endif()
if(EXISTS "${NGAGESDK_ROOT}/config.json")
  file(READ "${NGAGESDK_ROOT}/config.json" _ngage_cfg)
  string(JSON _ngage_cfg_llvm ERROR_VARIABLE _ngage_err GET "${_ngage_cfg}" llvm_bin)
  if(_ngage_cfg_llvm)
    list(APPEND _ngage_llvm_hints "${_ngage_cfg_llvm}")
  endif()
endif()
find_program(_ngage_ar NAMES llvm-ar PATHS ${_ngage_llvm_hints} NO_DEFAULT_PATH)
if(NOT _ngage_ar)
  find_program(_ngage_ar NAMES llvm-ar llvm-ar-20 llvm-ar-19 llvm-ar-18 llvm-ar-17)
endif()
set(CMAKE_AR "${_ngage_ar}" CACHE FILEPATH "Archiver" FORCE)
set(CMAKE_RANLIB "" CACHE FILEPATH "" FORCE)
set(CMAKE_C_ARCHIVE_FINISH "")
set(CMAKE_CXX_ARCHIVE_FINISH "")

# --- flags (the old toolchain put these in CMAKE_*_FLAGS_INIT) -------------------
# as before: optimisation is part of the default flags (code relies on inlining)
set(NGAGE_CPPFLAGS "-DFUNCTION_NAME=__FUNCTION__ -I${EPOC_EXTRAS}/include -O2 -fomit-frame-pointer")
if(NOT NGAGE_FIXED_POINT)
  string(APPEND NGAGE_CPPFLAGS " -fno-fixed-point")
endif()
set(CMAKE_C_FLAGS_INIT   "${NGAGE_CPPFLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${NGAGE_CPPFLAGS}")
set(CMAKE_C_FLAGS_RELEASE_INIT   "-O2 -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE_INIT "-O2 -DNDEBUG")
# Debug: DWARF 2 for C and C++.  C++ (GCC2 backend) drops to -O0 so gdb can step
# and show locals; C keeps the default -O2 because C99 'inline' code (e.g. Celeste)
# relies on inlining.  Override with CMAKE_<LANG>_FLAGS_DEBUG.
set(CMAKE_C_FLAGS_DEBUG_INIT   "-g")
set(CMAKE_CXX_FLAGS_DEBUG_INIT "-g -O0")
# Debug executables carry the ngage-link debug stub (inactive unless ngage-link debugs them)
set(CMAKE_EXE_LINKER_FLAGS_DEBUG_INIT "--ngage-debug-stub")
set(CMAKE_EXE_LINKER_FLAGS_INIT "")
set(CMAKE_C_STANDARD_LIBRARIES "")
set(CMAKE_CXX_STANDARD_LIBRARIES "")

# --- imported targets for SDK libraries (same names as before, and more) ---------
function(ngagesdk_add_static_imported_library TARGET IMPORTED_LOCATION)
  if(NOT TARGET "${TARGET}")
    add_library(${TARGET} STATIC IMPORTED GLOBAL)
    set_property(TARGET ${TARGET} PROPERTY IMPORTED_LOCATION "${IMPORTED_LOCATION}")
  endif()
endfunction()

function(_ngage_import_sdk_libs)
  # every converted import library: euser, cone, ws32, fbscli, ...
  file(GLOB _libs "${NGAGE_TOOLCHAIN_LIB}/implib/*.a")
  foreach(_l IN LISTS _libs)
    get_filename_component(_n "${_l}" NAME_WE)
    ngagesdk_add_static_imported_library(${_n} "${_l}")
  endforeach()
  # static GCC2 libraries converted to ELF: NRenderer, 3dtypes, egcc, ...
  file(GLOB _libs "${NGAGE_TOOLCHAIN_LIB}/coff2elf/*.a")
  foreach(_l IN LISTS _libs)
    get_filename_component(_n "${_l}" NAME_WE)
    ngagesdk_add_static_imported_library(${_n} "${_l}")
  endforeach()
  ngagesdk_add_static_imported_library(NRenderer "${NGAGE_TOOLCHAIN_LIB}/coff2elf/nrenderer.a")
  # compiler support libraries of the old toolchain are part of the runtime now
  foreach(_n libgcc libgcc_ngage libc_ngage)
    if(NOT TARGET ${_n})
      add_library(${_n} INTERFACE IMPORTED GLOBAL)
    endif()
  endforeach()
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/NGageHelpers.cmake")
# Created at the end of the top-level CMakeLists.txt, and only for names the project does not define
# itself: projects that build an SDK library from source (3dtypes, libc_ngage, ...) keep their own target.
# Linking by name works before that point, because link items are resolved at generate time.
get_property(_ngage_deferred DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY NGAGE_IMPORTS_DEFERRED)
if(NOT _ngage_deferred)
  set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY NGAGE_IMPORTS_DEFERRED TRUE)
  cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _ngage_import_sdk_libs)
  if(NGAGE_LINK_TARGETS)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _ngage_add_link_targets)
  endif()
endif()
