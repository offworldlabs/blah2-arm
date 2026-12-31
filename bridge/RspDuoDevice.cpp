#include "RspDuoDevice.h"

#include "SdrplayApi.h"

#include <cstdio>
#include <exception>
#include <stdexcept>

namespace
{

/// @brief What RspDuo's fatal handler throws where RspDuo would exit.
class RspDuoFailed : public std::runtime_error
{
public:
  RspDuoFailed() : std::runtime_error("RspDuo cannot carry on with the device") {}
};

[[noreturn]] void throw_failure()
{
  throw RspDuoFailed();
}

/// @brief The limits RspDuo enforces (its decimation map and validate(),
/// which exits on a breach), checked first so a bad HELLO never reaches the
/// device and the client is told which field is wrong.
bool supported(const iqstream::Hello &s, std::string &why)
{
  switch (s.fs)
  {
    case 2000000:
    case 1000000:
    case 500000:
    case 250000:
    case 125000:
    case 62500:
      break;
    default:
      why = "fs " + std::to_string(s.fs) + " Hz: the RSPduo runs at 2000000, 1000000, "
        "500000, 250000, 125000 or 62500 Hz";
      return false;
  }
  if (s.fc < 1 || s.fc > 2000000000)
    why = "fc " + std::to_string(s.fc) + " Hz: must be 1 Hz to 2 GHz";
  else if (s.bandwidthNumber != 0 && s.bandwidthNumber != 5 && s.bandwidthNumber != 50
      && s.bandwidthNumber != 100)
    why = "AGC bandwidth " + std::to_string(s.bandwidthNumber) + " Hz: must be 0, 5, 50 or 100";
  else if (s.agcSetPoint < -72 || s.agcSetPoint > 0)
    why = "AGC set point " + std::to_string(s.agcSetPoint) + " dBFS: must be -72 to 0";
  else if (s.gainReductionA < 20 || s.gainReductionA > 59)
    why = "gain reduction A " + std::to_string(s.gainReductionA) + " dB: must be 20 to 59";
  else if (s.gainReductionB < 20 || s.gainReductionB > 59)
    why = "gain reduction B " + std::to_string(s.gainReductionB) + " dB: must be 20 to 59";
  else if (s.lnaState < 1 || s.lnaState > 9)
    why = "LNA state " + std::to_string(s.lnaState) + ": must be 1 to 9";
  else
    return true;
  return false;
}

} // namespace

RspDuoDevice::RspDuoDevice(bool _verbose)
  : verbose(_verbose)
{
  RspDuo::fatal_handler = throw_failure;
}

RspDuoDevice::~RspDuoDevice()
{
  RspDuo::fatal_handler = nullptr;
}

std::string RspDuoDevice::failure_detail(const std::string &what)
{
  const std::string api = sdrplay::first_failure();
  return api.empty() ? what + " (see the log)" : what + ": " + api;
}

uint32_t RspDuoDevice::probe(std::string &detail)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (phase != Phase::Closed)
    return 0;
  switch (sdrplay::load(detail))
  {
    case sdrplay::Load::Missing:
      return iqstream::kErrorApiMissing;
    case sdrplay::Load::Broken:
      return iqstream::kErrorApiError;
    case sdrplay::Load::Ok:
      break;
  }

  sdrplay_api_ErrT err = sdrplay_api_Open();
  if (err != sdrplay_api_Success)
  {
    detail = std::string("cannot open the SDRplay API (is its service running?): ")
      + sdrplay_api_GetErrorString(err);
    return iqstream::kErrorApiError;
  }
  float version = 0;
  err = sdrplay_api_ApiVersion(&version);
  if (err != sdrplay_api_Success || version != SDRPLAY_API_VERSION)
  {
    if (err != sdrplay_api_Success)
      detail = std::string("cannot read the SDRplay API version: ") + sdrplay_api_GetErrorString(err);
    else
    {
      char text[96];
      std::snprintf(text, sizeof(text), "SDRplay API %.2f is installed; the bridge needs %.2f",
        static_cast<double>(version), static_cast<double>(SDRPLAY_API_VERSION));
      detail = text;
    }
    sdrplay::close();
    return iqstream::kErrorApiError;
  }
  err = sdrplay_api_LockDeviceApi();
  if (err != sdrplay_api_Success)
  {
    detail = std::string("cannot lock the SDRplay API: ") + sdrplay_api_GetErrorString(err);
    sdrplay::close();
    return iqstream::kErrorApiError;
  }
  sdrplay_api_DeviceT devices[SDRPLAY_MAX_DEVICES] = {};
  unsigned int count = 0;
  err = sdrplay_api_GetDevices(devices, &count, SDRPLAY_MAX_DEVICES);
  sdrplay_api_UnlockDeviceApi();
  sdrplay::close();
  if (err != sdrplay_api_Success)
  {
    detail = std::string("cannot list SDRplay devices: ") + sdrplay_api_GetErrorString(err);
    return iqstream::kErrorApiError;
  }
  for (unsigned int i = 0; i < count && i < SDRPLAY_MAX_DEVICES; i++)
  {
    if (devices[i].hwVer == SDRPLAY_RSPduo_ID)
      return 0;
  }
  detail = "no RSPduo found";
  if (count > 0)
    detail += " (" + std::to_string(count) + " other SDRplay device(s))";
  return iqstream::kErrorNoDevice;
}

uint32_t RspDuoDevice::open(const iqstream::Hello &settings, std::string &detail)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (phase != Phase::Closed)
  {
    detail = "the RSPduo is already open";
    return iqstream::kErrorDeviceError;
  }
  if (!supported(settings, detail))
    return iqstream::kErrorBadSettings;

  sdrplay::clear_failure();
  radio = std::make_unique<RspDuo>("RspDuo", settings.fc, settings.fs, "", &saveIq,
    settings.agcSetPoint, settings.bandwidthNumber, settings.gainReductionA,
    settings.gainReductionB, settings.lnaState, settings.dabNotch, settings.rfNotch,
    verbose, true);
  try
  {
    radio->start();
  }
  catch (const std::exception &)
  {
    detail = failure_detail("cannot set up the RSPduo");
    sdrplay::close();
    radio.reset();
    return iqstream::kErrorDeviceError;
  }

  // This session's counts and peak hold start here.
  radio->get_overload_counts(overloadBaseA, overloadBaseB);
  lostBase = radio->get_lost_samples();
  double peakA = 0, peakB = 0;
  radio->get_peak_dbfs(peakA, peakB);
  runningFs.store(settings.fs);
  runningFc.store(settings.fc);
  stopRequested.store(false);
  phase = Phase::Open;
  return 0;
}

uint32_t RspDuoDevice::run(IqData *buffer1, IqData *buffer2, std::string &detail)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (phase != Phase::Open)
      return 0;
    if (stopRequested.load())
    {
      sdrplay::close();
      phase = Phase::Closed;
      return 0;
    }
    phase = Phase::Running;
  }

  uint32_t code = 0;
  bool initialised = true;
  try
  {
    radio->process(buffer1, buffer2);
    if (!stopRequested.load())
    {
      code = iqstream::kErrorDeviceError;
      detail = "the RSPduo stopped streaming (see the log)";
    }
  }
  catch (const std::exception &)
  {
    // RspDuo has closed the API already; sdrplay::close() below finishes it.
    initialised = false;
    code = iqstream::kErrorDeviceError;
    detail = failure_detail("the RSPduo failed to start streaming");
  }

  std::lock_guard<std::mutex> lock(mutex);
  if (initialised)
  {
    sdrplay::clear_failure();
    try
    {
      radio->stop();
    }
    catch (const std::exception &)
    {
      if (code == 0)
      {
        code = iqstream::kErrorDeviceError;
        detail = failure_detail("cannot release the RSPduo");
      }
    }
  }
  sdrplay::close();
  phase = Phase::Closed;
  return code;
}

void RspDuoDevice::stop()
{
  stopRequested.store(true);
  RspDuo::halt();
  std::lock_guard<std::mutex> lock(mutex);
  if (phase == Phase::Open)
  {
    sdrplay::close();
    phase = Phase::Closed;
  }
}

bool RspDuoDevice::retune(uint32_t fc, int gainReductionA, int gainReductionB,
  int lnaState)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (phase != Phase::Running || stopRequested.load())
    return false;
  bool fcChanged = false;
  const bool applied = radio->retune(fc, gainReductionA, gainReductionB, lnaState, fcChanged);
  // Also when a gain failed: the frequency is set before the gains.
  runningFc.store(radio->get_fc());
  return applied;
}

iqstream::DeviceStatus RspDuoDevice::status()
{
  iqstream::DeviceStatus s;
  if (!radio)
    return s;
  radio->get_overload(s.overloadA, s.overloadB);
  unsigned long countA = 0, countB = 0;
  radio->get_overload_counts(countA, countB);
  s.overloadCountA = static_cast<uint32_t>(countA - overloadBaseA);
  s.overloadCountB = static_cast<uint32_t>(countB - overloadBaseB);
  radio->get_peak_dbfs(s.peakDbfsA, s.peakDbfsB);
  s.lost = radio->get_lost_samples() - lostBase;
  return s;
}
