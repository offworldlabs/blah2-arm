# retina-sdr-bridge: serves an SDRplay RSPduo to blah2 over the IQ stream
# protocol (docs/iq-stream.md), for blah2 running in Docker on a Mac. The
# targets are in ../bridge.cmake, shared with the Windows build.
cmake_minimum_required(VERSION 3.20)

# One universal binary for Apple silicon and Intel Macs. macOS 11 is the
# first release that runs on Apple silicon, so it is the oldest target a
# universal build can have.
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Architectures to build")
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Oldest macOS to run on")

project(retina-sdr-bridge LANGUAGES CXX)

include(${CMAKE_CURRENT_SOURCE_DIR}/../bridge.cmake)
