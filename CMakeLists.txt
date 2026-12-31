cmake_minimum_required(VERSION 3.8)
if(COMMAND cmake_policy)
  cmake_policy(SET CMP0003 NEW)
endif(COMMAND cmake_policy)

project(blah2)
include(CMakePrintHelpers)
include(CTest)

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Werror -O3 -march=armv8-a+simd")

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

add_executable(testInterpolate
  test/unit/process/detection/TestInterpolate.cpp
  src/process/detection/Interpolate.cpp
  src/data/Detection.cpp
  src/data/Map.cpp
)
# armadillo is linked only to pick up the vcpkg include path, which is
# where rapidjson lives; RAPIDJSON_INCLUDE_DIRS is NOTFOUND in this build.
target_link_libraries(testInterpolate PRIVATE
  Catch2::Catch2WithMain
  armadillo
)
set_target_properties(testInterpolate PROPERTIES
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

add_executable(testSocket
  test/unit/process/utility/TestSocket.cpp
  src/process/utility/Socket.cpp
)
target_link_libraries(testSocket PRIVATE
  Threads::Threads
  asio::asio
)
set_target_properties(testSocket PROPERTIES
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

add_executable(testSocketReconnect
  test/unit/process/utility/TestSocketReconnect.cpp
  src/process/utility/Socket.cpp
)
target_link_libraries(testSocketReconnect PRIVATE
  Threads::Threads
  asio::asio
)
set_target_properties(testSocketReconnect PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_TEST_UNIT_DIR}")

add_executable(testPeakHold
  test/unit/capture/TestPeakHold.cpp
)
set_target_properties(testPeakHold PROPERTIES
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
