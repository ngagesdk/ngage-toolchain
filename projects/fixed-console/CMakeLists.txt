cmake_minimum_required(VERSION 3.16)
project(FixedConsole C)
add_executable(fixedconsole main.c)
ngage_exe(fixedconsole UID3 0x10005680 STACK 0x4000 HEAP 0x1000 0x200000)
