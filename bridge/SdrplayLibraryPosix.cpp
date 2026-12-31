// macOS: the API is installed when its library and its launchd job exist;
// the library is opened with dlopen.
#include "SdrplayLibrary.h"

#include <cerrno>
#include <cstring>
#include <dlfcn.h>
#include <sys/stat.h>

namespace sdrplay::library
{

Load check(std::string &path, std::string &detail)
{
  struct stat info;
  if (::stat(kLibraryPath, &info) != 0)
  {
    detail = std::string("SDRplay API not installed: ") + kLibraryPath + ": "
      + std::strerror(errno);
    return Load::Missing;
  }
  if (::stat(kServicePath, &info) != 0)
  {
    detail = std::string("SDRplay API service not installed: ") + kServicePath + ": "
      + std::strerror(errno);
    return Load::Missing;
  }
  path = kLibraryPath;
  return Load::Ok;
}

void *open(const std::string &path, std::string &detail)
{
  void *library = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr)
  {
    const char *why = ::dlerror();
    detail = "cannot load the SDRplay API: " + (why != nullptr ? std::string(why) : path);
  }
  return library;
}

void *symbol(void *library, const char *name)
{
  return ::dlsym(library, name);
}

void close(void *library)
{
  ::dlclose(library);
}

} // namespace sdrplay::library
