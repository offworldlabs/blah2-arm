cmake_minimum_required(VERSION 3.8)
if(COMMAND cmake_policy)
  cmake_policy(SET CMP0003 NEW)
endif(COMMAND cmake_policy)

project(blah2)
include(CMakePrintHelpers)
include(CTest)

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Werror -O3")
# Baseline instruction set: ARMv8+SIMD runs on every 64-bit Pi; x86-64-v2 (SSE4.2,
# no AVX) runs on any desktop x86 CPU of the last decade. Other CPUs get no -march.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  string(APPEND CMAKE_CXX_FLAGS " -march=armv8-a+simd")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  string(APPEND CMAKE_CXX_FLAGS " -march=x86-64-v2")
endif()

find_package(Threads REQUIRED)
find_path(RAPIDJSON_INCLUDE_DIRS "rapidjson/allocators.h")
find_package(asio  REQUIRED)
find_package(ryml CONFIG REQUIRED)
find_package(httplib CONFIG REQUIRED)
find_package(Armadillo CONFIG REQUIRED)
find_package(Catch2 CONFIG REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(IIO REQUIRED libiio)



set(PROJECT_ROOT "${PROJECT_SOURCE_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_ROOT}/bin")
set(PROJECT_BINARY_TEST_DIR "${PROJECT_ROOT}/bin/test")
set(PROJECT_BINARY_TEST_UNIT_DIR "${PROJECT_BINARY_TEST_DIR}/unit")
set(PROJECT_BINARY_TEST_FUNCTIONAL_DIR "${PROJECT_BINARY_TEST_DIR}/functional")
set(PROJECT_BINARY_TEST_COMPARISON_DIR "${PROJECT_BINARY_TEST_DIR}/comparison")

message("Binary path: ${PROJECT_BINARY_DIR}")
message("Binary test path: ${PROJECT_BINARY_TEST_DIR}")

# include from top-level src dir
include_directories(src ${IIO_INCLUDE_DIRS})

# TODO: create FindSdrplay.cmake for this
add_library(sdrplay /usr/local/include/sdrplay_api.h)
set_target_properties(sdrplay PROPERTIES LINKER_LANGUAGE C)
target_link_libraries(sdrplay PUBLIC /usr/local/lib/libsdrplay_api.so.3.15)

# TODO: Move to separate src/CMakeLists.txt
add_executable(blah2
  src/blah2.cpp
  src/capture/Capture.cpp
  src/capture/Source.cpp
  src/capture/rspduo/RspDuo.cpp
  src/capture/network/Network.cpp
  src/process/ambiguity/Ambiguity.cpp
  src/process/clutter/WienerHopf.cpp
  src/process/detection/CfarDetector1D.cpp
  src/process/detection/Centroid.cpp
  src/process/detection/Interpolate.cpp
  src/process/spectrum/SpectrumAnalyser.cpp
  src/process/meta/HammingNumber.cpp
  src/process/utility/Socket.cpp
  src/data/IqCache.cpp
  src/data/IqData.cpp
  src/data/Map.cpp
  src/data/Detection.cpp
  src/data/TuningLog.cpp
  src/data/meta/Timing.cpp
)

target_link_libraries(blah2 PRIVATE 
  Threads::Threads
  asio::asio
  ryml::ryml
  httplib::httplib
  armadillo
  ${IIO_LIBRARIES}
  fftw3
  fftw3_threads
  sdrplay
  iqstream
)
target_include_directories(blah2 PRIVATE RAPIDJSON_INCLUDE_DIRS "rapidjson/allocators.h")

# Offline replay of IQ cache frames, shipped beside blah2. See docs/iq-cache.md.
add_executable(blah2_replay
  src/blah2_replay.cpp
  src/process/ambiguity/Ambiguity.cpp
  src/process/clutter/WienerHopf.cpp
  src/process/detection/CfarDetector1D.cpp
  src/process/detection/Centroid.cpp
  src/process/detection/Interpolate.cpp
  src/process/spectrum/SpectrumAnalyser.cpp
  src/process/meta/HammingNumber.cpp
  src/data/IqData.cpp
  src/data/Map.cpp
  src/data/Detection.cpp
)
target_link_libraries(blah2_replay PRIVATE
  Threads::Threads
  ryml::ryml
  armadillo
  fftw3
  fftw3_threads
)

# IQ stream protocol v1 and the server that streams an IqDevice over it.
# See docs/iq-stream.md. A program using IqStreamServer also compiles
# src/data/IqData.cpp.
add_library(iqstream STATIC
  src/capture/network/IqStream.cpp
  src/capture/network/IqStreamServer.cpp
  src/capture/network/Socket.cpp
)
target_link_libraries(iqstream PUBLIC
  Threads::Threads
)

# unit tests
add_executable(testAmbiguity
  test/unit/process/ambiguity/TestAmbiguity.cpp
  src/data/IqData.cpp
  src/data/Map.cpp
  src/process/ambiguity/Ambiguity.cpp
  src/process/meta/HammingNumber.cpp
)
target_link_libraries(testAmbiguity PRIVATE 
  Catch2::Catch2WithMain 
  fftw3 
  fftw3_threads
)
set_target_properties(testAmbiguity PROPERTIES 
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testHammingNumber
  test/unit/process/meta/TestHammingNumber.cpp
  src/process/meta/HammingNumber.cpp
)
target_link_libraries(testHammingNumber PRIVATE 
  Catch2::Catch2WithMain
)
set_target_properties(testHammingNumber PROPERTIES 
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testClutterFft
  test/unit/process/clutter/TestClutterFft.cpp
  src/process/clutter/WienerHopf.cpp
  src/data/IqData.cpp
)
target_link_libraries(testClutterFft PRIVATE 
  armadillo 
  fftw3 
  fftw3_threads
)
set_target_properties(testClutterFft PROPERTIES 
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testJsonKm
  test/unit/data/TestJsonKm.cpp
  src/data/Map.cpp
  src/data/Detection.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testJsonKm PRIVATE 
  armadillo
)
set_target_properties(testJsonKm PROPERTIES 
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testAmbiguityIndexing
  test/unit/process/ambiguity/TestAmbiguityIndexing.cpp
  src/data/Map.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testAmbiguityIndexing PRIVATE 
  armadillo
)
set_target_properties(testAmbiguityIndexing PROPERTIES 
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testCfarHoist
  test/unit/process/detection/TestCfarHoist.cpp
  src/process/detection/CfarDetector1D.cpp
  src/data/Map.cpp
  src/data/Detection.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testCfarHoist PRIVATE 
  armadillo
)
set_target_properties(testCfarHoist PROPERTIES 
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testCentroid
  test/unit/process/detection/TestCentroid.cpp
  src/process/detection/Centroid.cpp
  src/data/Detection.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testCentroid PRIVATE
  Catch2::Catch2WithMain
  armadillo
)
set_target_properties(testCentroid PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testDetectionLimits
  test/unit/process/detection/TestDetectionLimits.cpp
  src/process/detection/CfarDetector1D.cpp
  src/data/Map.cpp
  src/data/Detection.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testDetectionLimits PRIVATE
  Catch2::Catch2WithMain
  armadillo
)
set_target_properties(testDetectionLimits PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testCpiPipeline
  test/unit/process/utility/TestCpiPipeline.cpp
  src/data/IqData.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testCpiPipeline PRIVATE
  armadillo
)
set_target_properties(testCpiPipeline PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testStageOrder
  test/unit/process/clutter/TestStageOrder.cpp
  src/process/clutter/WienerHopf.cpp
  src/process/spectrum/SpectrumAnalyser.cpp
  src/data/IqData.cpp
)
target_link_libraries(testStageOrder PRIVATE
  armadillo
  fftw3
  fftw3_threads
)
set_target_properties(testStageOrder PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testIqData
  test/unit/data/TestIqData.cpp
  src/data/IqData.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testIqData PRIVATE
  armadillo
)
set_target_properties(testIqData PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testIqCache
  test/unit/data/TestIqCache.cpp
  src/data/IqCache.cpp
  src/data/IqData.cpp
  src/data/TuningLog.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testIqCache PRIVATE
  armadillo
  Threads::Threads
)
set_target_properties(testIqCache PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testTuningLog
  test/unit/data/TestTuningLog.cpp
  src/data/TuningLog.cpp
)
target_link_libraries(testTuningLog PRIVATE
  Threads::Threads
)
set_target_properties(testTuningLog PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testSpectrumFold
  test/unit/process/spectrum/TestSpectrumFold.cpp
  src/process/spectrum/SpectrumAnalyser.cpp
  src/data/IqData.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testSpectrumFold PRIVATE
  armadillo
  fftw3
  fftw3_threads
)
set_target_properties(testSpectrumFold PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testIqStream
  test/unit/capture/TestIqStream.cpp
)
target_link_libraries(testIqStream PRIVATE
  iqstream
)
set_target_properties(testIqStream PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testNetworkSource
  test/unit/capture/TestNetworkSource.cpp
  src/capture/network/Network.cpp
  src/capture/Source.cpp
  src/data/IqData.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testNetworkSource PRIVATE
  iqstream
  Threads::Threads
  armadillo
)
set_target_properties(testNetworkSource PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

# TODO: Unsure if will be using CTest.
add_test(NAME testSpectrumFold COMMAND testSpectrumFold)
add_test(NAME testIqData COMMAND testIqData)
add_test(NAME testIqCache COMMAND testIqCache)
add_test(NAME testTuningLog COMMAND testTuningLog)
add_test(NAME testAmbiguity COMMAND testAmbiguity)
add_test(NAME testClutterFft COMMAND testClutterFft)
add_test(NAME testJsonKm COMMAND testJsonKm)
add_test(NAME testAmbiguityIndexing COMMAND testAmbiguityIndexing)
add_test(NAME testCfarHoist COMMAND testCfarHoist)
add_test(NAME testCpiPipeline COMMAND testCpiPipeline)
add_test(NAME testStageOrder COMMAND testStageOrder)
add_test(NAME testIqStream COMMAND testIqStream)
add_test(NAME testNetworkSource COMMAND testNetworkSource)
