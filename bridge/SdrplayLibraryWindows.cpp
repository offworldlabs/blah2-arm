// Windows: SDRplay's API is found where its installer puts it (SdrplayApi.h)
// and checked in this order:
//  1. Installed: the library exists, at <Install_Dir>\x64\sdrplay_api.dll
//     when the registry has Install_Dir (64-bit view first, then the 32-bit
//     view the specification also names), else at the default path; and the
//     service is registered. Either one missing is Missing, and the detail
//     names everything looked at.
//  2. The service is running, else Broken: "SDRplay API service is not
//     running (<state>)". The library would load without it, but
//     sdrplay_api_Open() could only fail, with a vaguer error. When the
//     service manager cannot be asked, this check is skipped and Open()
//     reports a service that does not answer.
//  3. The caller loads the library; a failed load or a missing function is
//     Broken, as on macOS.
#include "SdrplayLibrary.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <vector>

namespace
{

std::string utf8(const std::wstring &text)
{
  const int length = static_cast<int>(text.size());
  const int size = length == 0 ? 0
    : ::WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
  if (size <= 0)
    return std::string();
  std::string out(static_cast<size_t>(size), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), size, nullptr, nullptr);
  return out;
}

std::wstring wide(const std::string &text)
{
  const int length = static_cast<int>(text.size());
  const int size = length == 0 ? 0
    : ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0);
  if (size <= 0)
    return std::wstring();
  std::wstring out(static_cast<size_t>(size), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, out.data(), size);
  return out;
}

/// @return Windows' message for an error code, and the code. Messages about
/// a file have "%1" where the file goes; the detail names the file before
/// the message.
std::string error_text(DWORD code)
{
  wchar_t *buffer = nullptr;
  const DWORD length = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
      | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, reinterpret_cast<wchar_t *>(&buffer), 0,
    nullptr);
  std::wstring text;
  if (length > 0 && buffer != nullptr)
    text.assign(buffer, length);
  if (buffer != nullptr)
    ::LocalFree(buffer);
  while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' '
      || text.back() == L'.'))
    text.pop_back();
  for (size_t at = text.find(L"%1"); at != std::wstring::npos; at = text.find(L"%1", at))
    text.replace(at, 2, L"the file");
  return (text.empty() ? std::string("Windows error") : utf8(text)) + " (error "
    + std::to_string(code) + ")";
}

bool not_found(DWORD code)
{
  return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
}

/// @brief A drive path ("C:\...") or a UNC path ("\\server\...").
bool absolute(const std::wstring &path)
{
  const bool drive = path.size() >= 3
    && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
    && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
  const bool unc = path.size() >= 3 && path[0] == L'\\' && path[1] == L'\\' && path[2] != L'\\';
  return drive || unc;
}

/// @brief Read Install_Dir from one registry view: a string, expanded if it
/// is REG_EXPAND_SZ.
/// @return ERROR_SUCCESS, or why not (ERROR_FILE_NOT_FOUND: no key or value).
LONG read_install_dir(REGSAM view, std::wstring &dir)
{
  HKEY key = nullptr;
  LONG rc = ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, sdrplay::kRegistryKey, 0, KEY_READ | view, &key);
  if (rc != ERROR_SUCCESS)
    return rc;
  DWORD type = 0;
  DWORD size = 0;
  rc = ::RegQueryValueExW(key, sdrplay::kRegistryValue, nullptr, &type, nullptr, &size);
  std::wstring value;
  if (rc == ERROR_SUCCESS)
  {
    // One character more than the data: a stored string may lack its
    // terminator.
    std::vector<wchar_t> data(size / sizeof(wchar_t) + 1, L'\0');
    rc = ::RegQueryValueExW(key, sdrplay::kRegistryValue, nullptr, &type,
      reinterpret_cast<BYTE *>(data.data()), &size);
    if (rc == ERROR_SUCCESS)
      value = data.data();
  }
  ::RegCloseKey(key);
  if (rc != ERROR_SUCCESS)
    return rc;
  if (type == REG_EXPAND_SZ)
  {
    const DWORD needed = ::ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
    std::vector<wchar_t> expanded(needed + 1, L'\0');
    if (needed == 0 || ::ExpandEnvironmentStringsW(value.c_str(), expanded.data(), needed + 1) == 0)
      return static_cast<LONG>(::GetLastError());
    value = expanded.data();
  }
  else if (type != REG_SZ)
    return ERROR_UNSUPPORTED_TYPE;
  dir = value;
  return ERROR_SUCCESS;
}

/// @brief Where the registry puts the API folder.
struct Registry
{
  /// @brief A usable Install_Dir was found.
  bool found = false;
  /// @brief The API folder, without a trailing backslash.
  std::wstring dir;
  /// @brief Where it came from, or what each registry view held, for details.
  std::string note;
};

Registry read_registry()
{
  struct View
  {
    REGSAM flag;
    const char *name;
  };
  static constexpr View kViews[] = {{KEY_WOW64_64KEY, "64-bit"}, {KEY_WOW64_32KEY, "32-bit"}};

  const std::string where = "Install_Dir in HKLM\\" + utf8(sdrplay::kRegistryKey);
  Registry registry;
  std::string views;
  for (const View &view : kViews)
  {
    std::wstring dir;
    const LONG rc = read_install_dir(view.flag, dir);
    if (rc == ERROR_SUCCESS && absolute(dir))
    {
      while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/'))
        dir.pop_back();
      registry.found = true;
      registry.dir = dir;
      registry.note = where + ", " + view.name + " registry view";
      return registry;
    }
    views += std::string(views.empty() ? "" : "; ") + view.name + " registry view: "
      + (rc == ERROR_SUCCESS ? "not an absolute path: " + utf8(dir)
        : not_found(static_cast<DWORD>(rc)) ? std::string("not found")
        : error_text(static_cast<DWORD>(rc)));
  }
  registry.note = "no usable " + where + " (" + views + ")";
  return registry;
}

enum class Service
{
  Missing,
  Running,
  NotRunning,
  /// @brief The service manager could not be asked.
  Unknown
};

const char *state_word(DWORD state)
{
  switch (state)
  {
    case SERVICE_STOPPED: return "stopped";
    case SERVICE_START_PENDING: return "start pending";
    case SERVICE_STOP_PENDING: return "stop pending";
    case SERVICE_RUNNING: return "running";
    case SERVICE_CONTINUE_PENDING: return "continue pending";
    case SERVICE_PAUSE_PENDING: return "pause pending";
    case SERVICE_PAUSED: return "paused";
    default: return "unknown state";
  }
}

/// @brief Ask the service manager about SDRplay's service. Needs no
/// administrator rights.
/// @param text Set to the state as a word when not running, or to why the
/// state is unknown.
Service query_service(std::string &text)
{
  const SC_HANDLE manager = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (manager == nullptr)
  {
    text = "cannot open the service manager: " + error_text(::GetLastError());
    return Service::Unknown;
  }
  const SC_HANDLE service = ::OpenServiceW(manager, sdrplay::kServiceName, SERVICE_QUERY_STATUS);
  if (service == nullptr)
  {
    const DWORD code = ::GetLastError();
    ::CloseServiceHandle(manager);
    if (code == ERROR_SERVICE_DOES_NOT_EXIST)
      return Service::Missing;
    text = "cannot open it: " + error_text(code);
    return Service::Unknown;
  }
  SERVICE_STATUS_PROCESS status{};
  DWORD needed = 0;
  const BOOL queried = ::QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
    reinterpret_cast<BYTE *>(&status), sizeof(status), &needed);
  const DWORD code = queried ? ERROR_SUCCESS : ::GetLastError();
  ::CloseServiceHandle(service);
  ::CloseServiceHandle(manager);
  if (!queried)
  {
    text = "cannot query it: " + error_text(code);
    return Service::Unknown;
  }
  if (status.dwCurrentState == SERVICE_RUNNING)
    return Service::Running;
  text = state_word(status.dwCurrentState);
  return Service::NotRunning;
}

} // namespace

namespace sdrplay::library
{

Load check(std::string &path, std::string &detail)
{
  const Registry registry = read_registry();
  const std::wstring library = registry.found
    ? registry.dir + L"\\" + kLibrarySubpath : std::wstring(kDefaultLibraryPath);
  const std::string shown = utf8(library);
  const DWORD attributes = ::GetFileAttributesW(library.c_str());
  const DWORD fileError = attributes == INVALID_FILE_ATTRIBUTES ? ::GetLastError() : ERROR_SUCCESS;
  std::string serviceText;
  const Service service = query_service(serviceText);

  if (fileError != ERROR_SUCCESS || service == Service::Missing)
  {
    detail = "SDRplay API not installed: "
      + (registry.found ? "library " + shown + " (" + registry.note + ")"
        : registry.note + "; library " + shown + " (default path)")
      + ": " + (fileError == ERROR_SUCCESS ? std::string("found")
        : not_found(fileError) ? std::string("not found") : error_text(fileError))
      + "; service " + utf8(kServiceName) + ": "
      + (service == Service::Missing ? std::string("not installed")
        : service == Service::Unknown ? serviceText : std::string("installed"));
    return Load::Missing;
  }
  if (service == Service::NotRunning)
  {
    detail = "SDRplay API service is not running (" + serviceText + ")";
    return Load::Broken;
  }
  path = shown;
  return Load::Ok;
}

void *open(const std::string &path, std::string &detail)
{
  // Errors come back as codes, never as a loader dialog (a bad image would
  // otherwise show one).
  DWORD previousMode = 0;
  const bool modeSet = ::SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX,
    &previousMode);
  // An absolute path, never a bare name: the library is not looked for on
  // PATH or in the working folder. The altered search path looks for what
  // the library imports in its own folder first.
  const HMODULE library = ::LoadLibraryExW(wide(path).c_str(), nullptr,
    LOAD_WITH_ALTERED_SEARCH_PATH);
  const DWORD code = library == nullptr ? ::GetLastError() : ERROR_SUCCESS;
  if (modeSet)
    ::SetThreadErrorMode(previousMode, nullptr);
  if (library == nullptr)
    detail = "cannot load the SDRplay API: " + path + ": " + error_text(code);
  return static_cast<void *>(library);
}

void *symbol(void *library, const char *name)
{
  return reinterpret_cast<void *>(::GetProcAddress(static_cast<HMODULE>(library), name));
}

void close(void *library)
{
  ::FreeLibrary(static_cast<HMODULE>(library));
}

} // namespace sdrplay::library
