# retina-sdr-bridge's targets, shared by the platform entries macos/ and
# windows/: each sets its platform's defaults, calls project() and includes
# this file, so the targets land in the top of the build directory.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Werror -O3")

option(BUILD_TESTING "Build the stream test" ON)

set(BRIDGE_DIR "${CMAKE_CURRENT_LIST_DIR}")
get_filename_component(BLAH2_SRC "${BRIDGE_DIR}/../src" ABSOLUTE)
get_filename_component(SDRPLAY_INC "${BRIDGE_DIR}/../lib/sdrplay-3.15.2/inc" ABSOLUTE)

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
  ${BLAH2_SRC}/capture/network/Socket.cpp
  ${BLAH2_SRC}/data/IqData.cpp
)
target_include_directories(iqstream_server PUBLIC ${BLAH2_SRC})
target_include_directories(iqstream_server SYSTEM PRIVATE ${rapidjson_SOURCE_DIR}/include)
target_link_libraries(iqstream_server PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(iqstream_server PUBLIC ws2_32)
endif()

# SDRplay's API is not linked: SdrplayApi.cpp loads the user's install at run
# time, so only the API headers in lib/ are needed to build. The platform half
# finds and opens the library: dlopen on macOS, LoadLibraryExW on Windows.
if(WIN32)
  set(SDRPLAY_LIBRARY_SOURCE ${BRIDGE_DIR}/SdrplayLibraryWindows.cpp)
else()
  set(SDRPLAY_LIBRARY_SOURCE ${BRIDGE_DIR}/SdrplayLibraryPosix.cpp)
endif()
# Everything but that half is a library, which the stream test links too.
add_library(rspduo_device STATIC
  ${BRIDGE_DIR}/RspDuoDevice.cpp
  ${BRIDGE_DIR}/SdrplayApi.cpp
  ${BLAH2_SRC}/capture/rspduo/RspDuo.cpp
  ${BLAH2_SRC}/capture/Source.cpp
  ${BLAH2_SRC}/data/TuningLog.cpp
)
target_include_directories(rspduo_device PUBLIC ${BRIDGE_DIR})
target_include_directories(rspduo_device SYSTEM PUBLIC ${SDRPLAY_INC})
target_link_libraries(rspduo_device PUBLIC iqstream_server)
if(WIN32)
  # sdrplay_api.h declares the functions dllimport for Windows; SdrplayApi.cpp
  # defines them here instead. The header leaves the qualifier to the build.
  target_compile_definitions(rspduo_device PUBLIC "_SDRPLAY_DLL_QUALIFIER=")
endif()
# RspDuo.h marks some of its overrides and not others. Clang warns about the
# mix; GCC, which builds blah2, has no such warning.
target_compile_options(rspduo_device PUBLIC -Wno-inconsistent-missing-override)

add_executable(retina-sdr-bridge
  ${BRIDGE_DIR}/main.cpp
  ${SDRPLAY_LIBRARY_SOURCE}
)
target_link_libraries(retina-sdr-bridge PRIVATE rspduo_device ${CMAKE_DL_LIBS})
if(WIN32)
  # The registry and the service manager.
  target_link_libraries(retina-sdr-bridge PRIVATE advapi32)
endif()

if(BUILD_TESTING)
  enable_testing()
  # The server streams a fake device, and the RSPduo's on a fake SDRplay
  # library, to blah2's Network source over loopback.
  add_executable(testBridgeStream
    ${BRIDGE_DIR}/test/TestBridgeStream.cpp
    ${BLAH2_SRC}/capture/network/Network.cpp
  )
  target_link_libraries(testBridgeStream PRIVATE rspduo_device)
  add_test(NAME testBridgeStream COMMAND testBridgeStream)
endif()
