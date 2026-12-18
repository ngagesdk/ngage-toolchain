cmake_minimum_required(VERSION 3.10)

project(gles C CXX)

# Symbian code: there is no host build of this example
if(NOT NGAGESDK)
  message(FATAL_ERROR "gles must be configured with the N-Gage toolchain file "
          "(CMAKE_TOOLCHAIN_FILE=<ngagesdk>/cmake/ngage-toolchain.cmake). If it was given, "
          "the build directory was first configured without it: delete the cache and reconfigure.")
endif()

add_executable(gles
  src/main.c
  src/ngage_window.cpp
)

set_property(TARGET gles PROPERTY C_STANDARD 99)

# ngage_window.cpp derives from CBase: keep it on GCC2 even with NGAGE_CXX_BACKEND=clang
if(COMMAND ngage_gcc2_sources)
  ngage_gcc2_sources(src/ngage_window.cpp)
endif()

# OpenGL ES 1.0 and EGL from the SDK; CONE and the window server for the native window
target_link_libraries(gles PRIVATE libgles_cm_noe libegl cone ws32 euser)

target_link_options(gles PRIVATE "SHELL:-s UID1=0x1000007a") # KExecutableImageUidValue, e32uid.h
target_link_options(gles PRIVATE "SHELL:-s UID2=0x100039ce") # KAppUidValue16, apadef.h
set(GLES_UID3 0x1000c55f)
target_link_options(gles PRIVATE "SHELL:-s UID3=${GLES_UID3}") # gles.exe UID -change me-

# OpenGL ES/EGL run-time (Hybrid Rasteroid 3.1, not part of the firmware):
# copied next to gles.exe and installed to \System\Libs by gles.sis
set(GLES_RASTEROID_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rasteroid")
foreach(_dll libEGL.dll libGLES_CM_NoE.dll)
  add_custom_command(TARGET gles POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GLES_RASTEROID_DIR}/${_dll}" "$<TARGET_FILE_DIR:gles>/${_dll}")
endforeach()

add_custom_target(gles-emulator-card
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/emulator-card/system/libs"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GLES_RASTEROID_DIR}/libEGL.dll"
          "${CMAKE_CURRENT_BINARY_DIR}/emulator-card/system/libs/libEGL.dll"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GLES_RASTEROID_DIR}/libGLES_CM_NoE.dll"
          "${CMAKE_CURRENT_BINARY_DIR}/emulator-card/system/libs/libGLES_CM_NoE.dll"
  VERBATIM)
add_dependencies(gles gles-emulator-card)

# gles.sis: needs the SDK's makesis (Windows)
file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}/gles.exe" GLES_EXE)
file(TO_NATIVE_PATH "${GLES_RASTEROID_DIR}" GLES_RASTEROID_NATIVE)
configure_file(res/gles.pkg.in "${CMAKE_CURRENT_BINARY_DIR}/gles.pkg" @ONLY NEWLINE_STYLE CRLF)
if(CMAKE_HOST_WIN32 AND EXISTS "${_NGAGE_TOOLS_DIR}/makesis.exe")
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gles.sis"
    COMMAND "${_NGAGE_TOOLS_DIR}/makesis.exe" gles.pkg gles.sis
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS gles "${CMAKE_CURRENT_BINARY_DIR}/gles.pkg"
            "${GLES_RASTEROID_DIR}/libEGL.dll" "${GLES_RASTEROID_DIR}/libGLES_CM_NoE.dll"
    VERBATIM)
  add_custom_target(gles_sis ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/gles.sis")
endif()
