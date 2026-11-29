# Exercises every helper function of the previous ngage-toolchain unchanged.
cmake_minimum_required(VERSION 3.10)
project(compat C)

add_executable(compat src/main.c)
target_link_options(compat PRIVATE "SHELL:-s UID1=0x1000007a" "SHELL:-s UID2=0x100039ce" "SHELL:-s UID3=0x10005999")
target_link_libraries(compat PRIVATE euser estlib)          # imported SDK targets

build_resource(${CMAKE_CURRENT_SOURCE_DIR}/res helloworld "")
add_library(mylib STATIC src/mylib.c)
build_dll(mylib mylib dll 0x10000079 0x1000008d 0x10005998 "")
copy_file(compat ${CMAKE_CURRENT_SOURCE_DIR}/res ${CMAKE_CURRENT_BINARY_DIR} compat.pkg)
add_custom_command(TARGET compat POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:compat> ${CMAKE_CURRENT_SOURCE_DIR}/res/compat.exe)
build_sis(${CMAKE_CURRENT_SOURCE_DIR}/res compat)
add_dependencies(compat.sis compat)
pack_assets(${CMAKE_CURRENT_SOURCE_DIR}/data "a.txt;b.txt")
