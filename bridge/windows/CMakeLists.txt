# retina-sdr-bridge.exe: the bridge for Windows x64, built from the same
# sources as the macOS one (targets in ../bridge.cmake) with llvm-mingw, the
# C++ runtime linked statically. From the repository root (CMake takes a
# relative toolchain path from the build directory, so pass it absolute):
#   cmake -S bridge/windows -B <build-dir> -G Ninja
#     -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw-x86_64.cmake" -DCMAKE_BUILD_TYPE=Release
#   cmake --build <build-dir>
cmake_minimum_required(VERSION 3.20)

project(retina-sdr-bridge LANGUAGES CXX)

if(NOT WIN32 OR MSVC)
  message(FATAL_ERROR "bridge/windows builds with llvm-mingw: pass "
    "-DCMAKE_TOOLCHAIN_FILE=<repository, absolute path>/cmake/llvm-mingw-x86_64.cmake")
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/../bridge.cmake)
