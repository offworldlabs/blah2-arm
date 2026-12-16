# retina-iq-standin: a synthetic IQ stream server, built on its own:
#   cmake -S tools/iq-standin -B tools/iq-standin/build && cmake --build tools/iq-standin/build
# For Windows x64, cross-built with llvm-mingw, from the repo root:
#   cmake -S tools/iq-standin -B <dir> -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw-x86_64.cmake" -DCMAKE_BUILD_TYPE=Release
cmake_minimum_required(VERSION 3.25...4.4)

project(retina-iq-standin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

# rapidjson, for IqData.cpp: the commit blah2's vcpkg build pins, headers only.
# SOURCE_SUBDIR points at a directory without a CMakeLists.txt, so none of its
# own targets or tests are configured. Offline, pass a checkout of that commit
# with -DFETCHCONTENT_SOURCE_DIR_RAPIDJSON=<dir>.
include(FetchContent)
FetchContent_Declare(rapidjson
  GIT_REPOSITORY https://github.com/Tencent/rapidjson.git
  GIT_TAG 24b5e7a8b27f42fa16b96fc70aade9106cf7102f
  GIT_SUBMODULES ""
  SOURCE_SUBDIR include)
FetchContent_MakeAvailable(rapidjson)

set(BLAH2_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../src)

add_executable(retina-iq-standin
  main.cpp
  SyntheticDevice.cpp
  SyntheticScene.cpp
  ${BLAH2_SRC}/capture/network/IqStream.cpp
  ${BLAH2_SRC}/capture/network/IqStreamServer.cpp
  ${BLAH2_SRC}/capture/network/Socket.cpp
  ${BLAH2_SRC}/data/IqData.cpp)
target_include_directories(retina-iq-standin PRIVATE ${BLAH2_SRC})
target_include_directories(retina-iq-standin SYSTEM PRIVATE ${rapidjson_SOURCE_DIR}/include)
target_compile_options(retina-iq-standin PRIVATE -Wall -Werror -O3)
target_link_libraries(retina-iq-standin PRIVATE Threads::Threads)
if(WIN32)
  target_link_libraries(retina-iq-standin PRIVATE ws2_32)
endif()
