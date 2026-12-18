# Compatibility entry point of the previous toolchain ("cmake -P setup/setup.cmake").
# Release packages are complete and need no setup.  In a source checkout this
# runs ngage-setup, which downloads the SDK and builds the libraries.
cmake_minimum_required(VERSION 3.19)
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(_args)
if(EXISTS "${_root}/sdk/sdk/6.1/Series60/Epoc32/Include/e32std.h" AND EXISTS "${_root}/lib/implib/euser.a")
  # SDK and libraries are there; refresh ngage-link, its agent, GDB and the emulator.
  if(NOT EXISTS "${_root}/device/ngagelink/CMakeLists.txt")    # release package: complete as shipped
    message(STATUS "N-Gage SDK is ready: ${_root}")
    message(STATUS "Toolchain file: ${_root}/cmake/ngage-toolchain.cmake")
    return()
  endif()
  set(_args --refresh-tools)
endif()
if(DEFINED ENV{NGAGE_EMU_SOURCE} AND NOT "$ENV{NGAGE_EMU_SOURCE}" STREQUAL "")
  list(APPEND _args --ngage-emu-source "$ENV{NGAGE_EMU_SOURCE}")
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}" -u "${_root}/python/ngage/launch.py" ngage-setup ${_args}
                RESULT_VARIABLE _r)
if(NOT _r EQUAL 0)
  message(FATAL_ERROR "ngage-setup failed (${_r})")
endif()
message(STATUS "N-Gage SDK is ready: ${_root}")
message(STATUS "Toolchain file: ${_root}/cmake/ngage-toolchain.cmake")
