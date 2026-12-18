# Strict C99 hides glibc's networking declarations used by SDL3_net.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_DEFAULT_SOURCE)
endif()
