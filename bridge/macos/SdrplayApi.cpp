#include "SdrplayApi.h"

#include "sdrplay_api.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <sys/stat.h>

namespace
{

using sdrplay::kLibraryPath;
using sdrplay::kServicePath;

/// @brief The library functions the forwarders call.
struct Functions
{
  sdrplay_api_Open_t open = nullptr;
  sdrplay_api_Close_t close = nullptr;
  sdrplay_api_ApiVersion_t apiVersion = nullptr;
  sdrplay_api_LockDeviceApi_t lockDeviceApi = nullptr;
  sdrplay_api_UnlockDeviceApi_t unlockDeviceApi = nullptr;
  sdrplay_api_GetDevices_t getDevices = nullptr;
  sdrplay_api_SelectDevice_t selectDevice = nullptr;
  sdrplay_api_ReleaseDevice_t releaseDevice = nullptr;
  sdrplay_api_GetErrorString_t getErrorString = nullptr;
  sdrplay_api_DebugEnable_t debugEnable = nullptr;
  sdrplay_api_GetDeviceParams_t getDeviceParams = nullptr;
  sdrplay_api_Init_t init = nullptr;
  sdrplay_api_Uninit_t uninit = nullptr;
  sdrplay_api_Update_t update = nullptr;
};

/// @brief What the forwarded calls opened and have not closed yet.
struct Session
{
  bool open = false;
  bool locked = false;
  sdrplay_api_DeviceT *selected = nullptr;
  HANDLE streaming = nullptr;
};

// The table is written once, under loadMutex, before loaded is set; it never
// changes after that and the library is never unloaded.
std::mutex loadMutex;
Functions api;
std::atomic<bool> loaded{false};

std::mutex sessionMutex;
Session session;
std::string failure;

template <typename T>
bool resolve(void *library, const char *name, T &function, std::string &detail)
{
  void *symbol = ::dlsym(library, name);
  if (symbol == nullptr)
  {
    detail = std::string("SDRplay API library ") + kLibraryPath + " has no " + name;
    return false;
  }
  function = reinterpret_cast<T>(symbol);
  return true;
}

const Functions *functions()
{
  return loaded.load(std::memory_order_acquire) ? &api : nullptr;
}

sdrplay_api_ErrT note(const char *name, sdrplay_api_ErrT err)
{
  if (err != sdrplay_api_Success)
  {
    const std::string what = std::string(name) + ": " + sdrplay_api_GetErrorString(err);
    std::lock_guard<std::mutex> lock(sessionMutex);
    if (failure.empty())
      failure = what;
  }
  return err;
}

template <typename Function, typename... Args>
sdrplay_api_ErrT forward(const char *name, Function Functions::*member, Args... args)
{
  const Functions *f = functions();
  return note(name, f == nullptr ? sdrplay_api_Fail : (f->*member)(args...));
}

} // namespace

namespace sdrplay
{

Load load(std::string &detail)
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

  std::lock_guard<std::mutex> lock(loadMutex);
  if (loaded.load())
    return Load::Ok;
  void *library = ::dlopen(kLibraryPath, RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr)
  {
    const char *why = ::dlerror();
    detail = std::string("cannot load the SDRplay API: ") + (why != nullptr ? why : kLibraryPath);
    return Load::Broken;
  }
  Functions found;
  if (!resolve(library, "sdrplay_api_Open", found.open, detail)
      || !resolve(library, "sdrplay_api_Close", found.close, detail)
      || !resolve(library, "sdrplay_api_ApiVersion", found.apiVersion, detail)
      || !resolve(library, "sdrplay_api_LockDeviceApi", found.lockDeviceApi, detail)
      || !resolve(library, "sdrplay_api_UnlockDeviceApi", found.unlockDeviceApi, detail)
      || !resolve(library, "sdrplay_api_GetDevices", found.getDevices, detail)
      || !resolve(library, "sdrplay_api_SelectDevice", found.selectDevice, detail)
      || !resolve(library, "sdrplay_api_ReleaseDevice", found.releaseDevice, detail)
      || !resolve(library, "sdrplay_api_GetErrorString", found.getErrorString, detail)
      || !resolve(library, "sdrplay_api_DebugEnable", found.debugEnable, detail)
      || !resolve(library, "sdrplay_api_GetDeviceParams", found.getDeviceParams, detail)
      || !resolve(library, "sdrplay_api_Init", found.init, detail)
      || !resolve(library, "sdrplay_api_Uninit", found.uninit, detail)
      || !resolve(library, "sdrplay_api_Update", found.update, detail))
  {
    ::dlclose(library);
    return Load::Broken;
  }
  api = found;
  loaded.store(true, std::memory_order_release);
  return Load::Ok;
}

std::string first_failure()
{
  std::lock_guard<std::mutex> lock(sessionMutex);
  return failure;
}

void clear_failure()
{
  std::lock_guard<std::mutex> lock(sessionMutex);
  failure.clear();
}

void close()
{
  bool open;
  {
    std::lock_guard<std::mutex> lock(sessionMutex);
    open = session.open;
  }
  if (open)
    sdrplay_api_Close();
}

} // namespace sdrplay

extern "C"
{

sdrplay_api_ErrT sdrplay_api_Open(void)
{
  const sdrplay_api_ErrT err = forward("sdrplay_api_Open", &Functions::open);
  if (err == sdrplay_api_Success)
  {
    std::lock_guard<std::mutex> lock(sessionMutex);
    session.open = true;
  }
  return err;
}

sdrplay_api_ErrT sdrplay_api_Close(void)
{
  const Functions *f = functions();
  if (f == nullptr)
    return note("sdrplay_api_Close", sdrplay_api_Fail);
  Session left;
  {
    std::lock_guard<std::mutex> lock(sessionMutex);
    left = session;
    session = Session();
  }
  // RspDuo's error paths close the API with the device still streaming or
  // selected. Stop and release it first, so no stream callback runs after the
  // close and the next client finds the device free.
  if (left.streaming != nullptr)
    f->uninit(left.streaming);
  if (left.selected != nullptr)
    f->releaseDevice(left.selected);
  if (left.locked)
    f->unlockDeviceApi();
  return note("sdrplay_api_Close", f->close());
}

sdrplay_api_ErrT sdrplay_api_ApiVersion(float *apiVer)
{
  return forward("sdrplay_api_ApiVersion", &Functions::apiVersion, apiVer);
}

sdrplay_api_ErrT sdrplay_api_LockDeviceApi(void)
{
  const sdrplay_api_ErrT err = forward("sdrplay_api_LockDeviceApi", &Functions::lockDeviceApi);
  if (err == sdrplay_api_Success)
  {
    std::lock_guard<std::mutex> lock(sessionMutex);
    session.locked = true;
  }
  return err;
}

sdrplay_api_ErrT sdrplay_api_UnlockDeviceApi(void)
{
  const sdrplay_api_ErrT err = forward("sdrplay_api_UnlockDeviceApi", &Functions::unlockDeviceApi);
  std::lock_guard<std::mutex> lock(sessionMutex);
  session.locked = false;
  return err;
}

sdrplay_api_ErrT sdrplay_api_GetDevices(sdrplay_api_DeviceT *devices,
  unsigned int *numDevs, unsigned int maxDevs)
{
  return forward("sdrplay_api_GetDevices", &Functions::getDevices, devices, numDevs, maxDevs);
}

sdrplay_api_ErrT sdrplay_api_SelectDevice(sdrplay_api_DeviceT *device)
{
  const sdrplay_api_ErrT err = forward("sdrplay_api_SelectDevice", &Functions::selectDevice, device);
  if (err == sdrplay_api_Success)
  {
    std::lock_guard<std::mutex> lock(sessionMutex);
    session.selected = device;
  }
  return err;
}

sdrplay_api_ErrT sdrplay_api_ReleaseDevice(sdrplay_api_DeviceT *device)
{
  const sdrplay_api_ErrT err = forward("sdrplay_api_ReleaseDevice", &Functions::releaseDevice, device);
  std::lock_guard<std::mutex> lock(sessionMutex);
  session.selected = nullptr;
  return err;
}

const char *sdrplay_api_GetErrorString(sdrplay_api_ErrT err)
{
  const Functions *f = functions();
  if (f == nullptr)
    return "SDRplay API not loaded";
  const char *text = f->getErrorString(err);
  return text != nullptr ? text : "unknown SDRplay API error";
}

sdrplay_api_ErrT sdrplay_api_DebugEnable(HANDLE dev, sdrplay_api_DbgLvl_t enable)
{
  return forward("sdrplay_api_DebugEnable", &Functions::debugEnable, dev, enable);
}

sdrplay_api_ErrT sdrplay_api_GetDeviceParams(HANDLE dev,
  sdrplay_api_DeviceParamsT **deviceParams)
{
  return forward("sdrplay_api_GetDeviceParams", &Functions::getDeviceParams, dev, deviceParams);
}

sdrplay_api_ErrT sdrplay_api_Init(HANDLE dev, sdrplay_api_CallbackFnsT *callbackFns,
  void *cbContext)
{
  const sdrplay_api_ErrT err = forward("sdrplay_api_Init", &Functions::init, dev,
    callbackFns, cbContext);
  if (err == sdrplay_api_Success)
  {
    std::lock_guard<std::mutex> lock(sessionMutex);
    session.streaming = dev;
  }
  return err;
}

sdrplay_api_ErrT sdrplay_api_Uninit(HANDLE dev)
{
  const sdrplay_api_ErrT err = forward("sdrplay_api_Uninit", &Functions::uninit, dev);
  std::lock_guard<std::mutex> lock(sessionMutex);
  session.streaming = nullptr;
  return err;
}

sdrplay_api_ErrT sdrplay_api_Update(HANDLE dev, sdrplay_api_TunerSelectT tuner,
  sdrplay_api_ReasonForUpdateT reasonForUpdate,
  sdrplay_api_ReasonForUpdateExtension1T reasonForUpdateExt1)
{
  return forward("sdrplay_api_Update", &Functions::update, dev, tuner, reasonForUpdate,
    reasonForUpdateExt1);
}

} // extern "C"
