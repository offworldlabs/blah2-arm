/// @file SdrplayApi.h
/// @brief SDRplay's API, loaded at run time from the user's own install.
/// @details The bridge does not link libsdrplay_api. SdrplayApi.cpp defines
/// the sdrplay_api_* functions that RspDuo.cpp and the bridge call, and each
/// forwards to the installed library once load() has found it; until then
/// they fail with sdrplay_api_Fail. So the bridge starts on a Mac without the
/// API and reports it missing, takes up an API installed while it runs at the
/// next client, and contains nothing of SDRplay's.
///
/// The forwarders also note what is open (API, device lock, selected device,
/// streaming device), so close() can undo whatever an error left behind.

#ifndef SDRPLAYAPI_H
#define SDRPLAYAPI_H

#include <string>

namespace sdrplay
{

/// @brief Where SDRplay's macOS installer links the API library.
constexpr const char *kLibraryPath = "/usr/local/lib/libsdrplay_api.so.3";

/// @brief The launchd job SDRplay's macOS installer adds for its API service.
constexpr const char *kServicePath = "/Library/LaunchDaemons/com.sdrplay.service.plist";

enum class Load
{
  /// @brief Installed, loaded, and every function resolved.
  Ok,
  /// @brief Not installed: the library or the service job is missing.
  Missing,
  /// @brief Installed, but the library cannot be loaded or lacks a function.
  Broken
};

/// @brief Check the install and load the library if not loaded yet.
/// @details Installed means kLibraryPath resolves to an existing file and
/// kServicePath exists. A failed load is tried again on the next call; a
/// loaded library stays loaded.
/// @param detail Set to what is missing or broken on failure.
/// @return The outcome.
Load load(std::string &detail);

/// @brief The first forwarded call that failed since clear_failure(), as
/// "<function>: <SDRplay error>". Empty if none did.
std::string first_failure();

/// @brief Forget the noted failure.
void clear_failure();

/// @brief Undo what the forwarded calls left open: uninitialise a streaming
/// device, release a selected one, unlock and close the API. Harmless when
/// nothing is open.
void close();

} // namespace sdrplay

#endif
