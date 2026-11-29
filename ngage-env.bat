@echo off
rem Run this file (or call it from a script) to use the N-Gage SDK in this shell.
set "NGAGESDK=%~dp0"
set "NGAGESDK=%NGAGESDK:~0,-1%"
set "NGAGESDK=%NGAGESDK:\=/%"
set "CMAKE_TOOLCHAIN_FILE=%NGAGESDK%/cmake/ngage-toolchain.cmake"
set "PATH=%~dp0bin;%~dp0llvm\bin;%PATH%"
rem set NGAGESDK_VERBOSE=1
