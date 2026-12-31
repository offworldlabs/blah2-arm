/// @file SdrplayLibrary.h
/// @brief The platform half of SdrplayApi.cpp: checks SDRplay's install and
/// opens its library. SdrplayLibraryPosix.cpp uses dlopen,
/// SdrplayLibraryWindows.cpp LoadLibraryExW; both take absolute paths only.

#ifndef SDRPLAYLIBRARY_H
#define SDRPLAYLIBRARY_H

#include "SdrplayApi.h"

#include <string>

namespace sdrplay::library
{

/// @brief Check that the API is installed and usable.
/// @param path Set to the library to open (UTF-8) when the result is Ok.
/// @param detail Set to what was checked and found wanting otherwise.
/// @return Ok, Missing (not installed) or Broken (installed, not usable).
Load check(std::string &path, std::string &detail);

/// @brief Open the library at an absolute path.
/// @param detail Set to the reason on failure.
/// @return The library, or nullptr.
void *open(const std::string &path, std::string &detail);

/// @return The address of a function in the library, or nullptr.
void *symbol(void *library, const char *name);

/// @brief Unload a library open() returned.
void close(void *library);

} // namespace sdrplay::library

#endif
