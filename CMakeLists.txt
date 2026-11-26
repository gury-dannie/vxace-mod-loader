cmake_minimum_required(VERSION 3.16)
project(VXAceModLoader CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MINGW)
    add_compile_options(-m32)
    add_link_options(-m32 -static -static-libgcc -static-libstdc++)
endif()

# 1. Payload DLL -> outputs ModPayload.dll
add_library(ModPayload SHARED payloader/mod_payload.cpp)
set_target_properties(ModPayload PROPERTIES PREFIX "")

# 2. CLI Launcher -> outputs vxamod.exe
add_executable(vxamod mod_loader/main.cpp)
target_include_directories(vxamod PRIVATE mod_loader/include)
