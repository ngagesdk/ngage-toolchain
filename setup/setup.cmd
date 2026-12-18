@echo off
setlocal
set NGAGE_SETUP_CONSOLE=1
cmake -P "%~dp0setup.cmake"
