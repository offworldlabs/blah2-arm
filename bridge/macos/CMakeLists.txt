# retina-sdr-bridge: serves an SDRplay RSPduo to blah2 over the IQ stream
# protocol (docs/iq-stream.md), for blah2 running in Docker on a Mac.
cmake_minimum_required(VERSION 3.20)

# One universal binary for Apple silicon and Intel Macs. macOS 11 is the
# first release that runs on Apple silicon, so it is the oldest target a
# universal build can have.
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Architectures to build")
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Oldest macOS to run on")

project(retina-sdr-bridge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Werror -O3")

option(BUILD_TESTING "Build the stream test" ON)

set(BLAH2_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
set(SDRPLAY_INC "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/sdrplay-3.15.2/inc")

find_package(Threads REQUIRED)

# rapidjson (MIT), headers only, for IqData.cpp: the commit blah2's vcpkg
# uses. Offline: -DFETCHCONTENT_SOURCE_DIR_RAPIDJSON=<checkout>.
include(FetchContent)
FetchContent_Declare(rapidjson
  GIT_REPOSITORY https://github.com/Tencent/rapidjson.git
  GIT_TAG 24b5e7a8b27f42fa16b96fc70aade9106cf7102f
  # No CMakeLists.txt there, so the headers are fetched and nothing is built.
  SOURCE_SUBDIR include
)
FetchContent_MakeAvailable(rapidjson)

# The IQ stream server and the IqData buffers it pumps.
add_library(iqstream_server STATIC
  ${BLAH2_SRC}/capture/network/IqStream.cpp
  ${BLAH2_SRC}/capture/network/IqStreamServer.cpp
  ${BLAH2_SRC}/data/IqData.cpp
)
target_include_directories(iqstream_server PUBLIC ${BLAH2_SRC})
target_include_directories(iqstream_server SYSTEM PRIVATE ${rapidjson_SOURCE_DIR}/include)
target_link_libraries(iqstream_server PUBLIC Threads::Threads)

# SDRplay's API is not linked: SdrplayApi.cpp loads the user's install at run
# time, so only the API headers in lib/ are needed to build.
add_executable(retina-sdr-bridge
  main.cpp
  RspDuoDevice.cpp
  SdrplayApi.cpp
  ${BLAH2_SRC}/capture/rspduo/RspDuo.cpp
  ${BLAH2_SRC}/capture/Source.cpp
  ${BLAH2_SRC}/data/TuningLog.cpp
)
target_include_directories(retina-sdr-bridge SYSTEM PRIVATE ${SDRPLAY_INC})
target_link_libraries(retina-sdr-bridge PRIVATE iqstream_server ${CMAKE_DL_LIBS})
# RspDuo.h marks some of its overrides and not others. Clang warns about the
# mix; GCC, which builds blah2, has no such warning.
target_compile_options(retina-sdr-bridge PRIVATE -Wno-inconsistent-missing-override)

if(BUILD_TESTING)
  enable_testing()
  # The server streams a fake device to blah2's Network source over loopback.
  add_executable(testBridgeStream
    test/TestBridgeStream.cpp
    ${BLAH2_SRC}/capture/network/Network.cpp
    ${BLAH2_SRC}/capture/Source.cpp
  )
  target_link_libraries(testBridgeStream PRIVATE iqstream_server)
  add_test(NAME testBridgeStream COMMAND testBridgeStream)
endif()
