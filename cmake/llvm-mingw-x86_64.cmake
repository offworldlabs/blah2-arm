# Toolchain file for building Windows x86_64 (UCRT) binaries with llvm-mingw.
# Container or Linux host: put the llvm-mingw bin directory on PATH.
#   cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw-x86_64.cmake" ...
# Windows host: unzip the pinned llvm-mingw release and put its bin directory on PATH,
# or pass -DLLVM_MINGW_ROOT=<unzipped directory>.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

if(NOT LLVM_MINGW_ROOT AND DEFINED ENV{LLVM_MINGW_ROOT})
  set(LLVM_MINGW_ROOT "$ENV{LLVM_MINGW_ROOT}")
endif()
if(LLVM_MINGW_ROOT)
  list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES LLVM_MINGW_ROOT)
  set(_llvm_mingw_hints HINTS "${LLVM_MINGW_ROOT}/bin" NO_DEFAULT_PATH)
else()
  set(_llvm_mingw_hints)
endif()

set(_triple x86_64-w64-mingw32)
find_program(_llvm_mingw_cc ${_triple}-clang ${_llvm_mingw_hints} REQUIRED)
find_program(_llvm_mingw_cxx ${_triple}-clang++ ${_llvm_mingw_hints} REQUIRED)
find_program(_llvm_mingw_rc ${_triple}-windres ${_llvm_mingw_hints} REQUIRED)
set(CMAKE_C_COMPILER "${_llvm_mingw_cc}")
set(CMAKE_CXX_COMPILER "${_llvm_mingw_cxx}")
set(CMAKE_RC_COMPILER "${_llvm_mingw_rc}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
