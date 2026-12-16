/// @file SdrplayApi.h
/// @brief SDRplay's API, loaded at run time from the user's own install.
/// @details The bridge does not link libsdrplay_api. SdrplayApi.cpp defines
/// the sdrplay_api_* functions that RspDuo.cpp and the bridge call, and each
/// forwards to the installed library once load() has found it; until then
/// they fail with sdrplay_api_Fail. So the bridge starts on a Mac without the
/// API and reports it missing, takes up an API installed while it runs at the
/// next client, and contains nothing of SDRplay's. SdrplayLibrary.h finds and
/// opens the library on each platform; Windows works the same way.
///
/// The forwarders also note what is open (API, device lock, selected device,
/// streaming device), so close() can undo whatever an error left behind.

#ifndef SDRPLAYAPI_H
#define SDRPLAYAPI_H

#include <string>

namespace sdrplay
{

#ifndef _WIN32
/// @brief Where SDRplay's macOS installer links the API library.
constexpr const char *kLibraryPath = "/usr/local/lib/libsdrplay_api.so.3";

/// @brief The launchd job SDRplay's macOS installer adds for its API service.
constexpr const char *kServicePath = "/Library/LaunchDaemons/com.sdrplay.service.plist";
#else
// Where SDRplay's installer puts the API: SDRplay API specification v3.15, section 6.
/// @brief The key under HKEY_LOCAL_MACHINE that SDRplay's installer writes.
constexpr const wchar_t *kRegistryKey = LR"(SOFTWARE\SDRplay\Service\API)";
/// @brief The value under kRegistryKey that holds the API folder.
constexpr const wchar_t *kRegistryValue = LR"(Install_Dir)";
/// @brief The x64 library, relative to the API folder.
constexpr const wchar_t *kLibrarySubpath = LR"(x64\sdrplay_api.dll)";
/// @brief The x64 library of a default install, for when the registry has
/// no Install_Dir.
constexpr const wchar_t *kDefaultLibraryPath = LR"(C:\Program Files\SDRplay\API\x64\sdrplay_api.dll)";
/// @brief The Windows service SDRplay's installer registers for its API.
constexpr const wchar_t *kServiceName = LR"(SDRPlayAPIService)";
#endif

enum class Load
{
  /// @brief Installed, loaded, and every function resolved.
  Ok,
  /// @brief Not installed: the library or the service job is missing.
  Missing,
  /// @brief Installed, but the library cannot be loaded or lacks a function
  /// (Windows: or the service is not running).
  Broken
};

/// @brief Check the install and load the library if not loaded yet.
/// @details Installed means kLibraryPath resolves to an existing file and
/// kServicePath exists (Windows: see SdrplayLibraryWindows.cpp). A failed
/// load is tried again on the next call; a loaded library stays loaded.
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
