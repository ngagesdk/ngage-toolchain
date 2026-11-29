# The SDK's HelloWorld example built with ngage-llvm: framework classes use the
# Symbian GCC2 C++ ABI (they derive from CAknApplication, CCoeControl, ...).
cmake_minimum_required(VERSION 3.16)
project(HelloWorld CXX)
set(SRC helloworld_application.cpp helloworld_appui.cpp helloworld_appview.cpp
        helloworld_document.cpp helloworld_main.cpp)
add_executable(HelloWorld ${SRC})
ngage_gcc2_sources(${SRC})
ngage_app(HelloWorld UID3 0x10008ACE)
ngage_resource(HelloWorld helloworld.rss UID2 0x100039CE UID3 0x10008ACE)
target_link_libraries(HelloWorld PRIVATE apparc cone eikcore)
