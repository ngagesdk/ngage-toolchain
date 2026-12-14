# Compatibility entry point of the previous toolchain ("cmake -P setup/setup.cmake").
# Release packages are complete and need no setup.  In a source checkout this
# runs ngage-setup, which downloads the SDK and builds the libraries.
cmake_minimum_required(VERSION 3.19)
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(EXISTS "${_root}/sdk/sdk/6.1/Series60/Epoc32/Include/e32std.h" AND EXISTS "${_root}/lib/implib/euser.a")
  message(STATUS "N-Gage SDK is ready: ${_root}")
  message(STATUS "Toolchain file: ${_root}/cmake/ngage-toolchain.cmake")
  return()
endif()
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" -u "${_root}/python/ngage/launch.py" ngage-setup
                RESULT_VARIABLE _r)
if(NOT _r EQUAL 0)
  message(FATAL_ERROR "ngage-setup failed (${_r})")
endif()
