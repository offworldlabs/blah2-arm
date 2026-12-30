/// @file IqDevice.h
/// @class IqDevice
/// @brief A two-channel IQ source that IqStreamServer streams to a client.
/// @details The server calls probe(), open() and stop() from its own thread,
/// run() from a device thread, and while run() is active ready() and retune()
/// from a tuning thread and fs(), fc() and status() from its pump thread, so
/// those five and stop() must be thread-safe. ERROR codes are the
/// iqstream::kError* values.

#ifndef IQDEVICE_H
#define IQDEVICE_H

#include "capture/network/IqStream.h"
#include "data/IqData.h"

#include <stdint.h>
#include <string>

namespace iqstream
{

/// @brief Overload, peak level and lost samples, as DATA reports them.
struct DeviceStatus
{
  bool overloadA = false;
  bool overloadB = false;
  /// @brief Overload onsets since open().
  uint32_t overloadCountA = 0;
  uint32_t overloadCountB = 0;
  /// @brief Peak sample level since the previous status() call, dBFS
  /// (0 = full scale). -200 when there is none.
  double peakDbfsA = -200.0;
  double peakDbfsB = -200.0;
  /// @brief Samples per channel lost since open() before they reached run()'s
  /// buffers. Never goes down.
  uint64_t lost = 0;
};

class IqDevice
{
public:
  virtual ~IqDevice() = default;

  /// @brief Name reported in the status lines' "source".
  /// @return "rspduo" or "synthetic".
  virtual const char *source() const = 0;

  /// @brief Readiness check, at startup and before every open().
  /// @param detail Set to a human-readable reason on failure.
  /// @return 0 if open() can be tried, else kErrorApiMissing, kErrorApiError
  /// or kErrorNoDevice. Default: always ready.
  virtual uint32_t probe(std::string &detail) { (void)detail; return 0; }

  /// @brief Open and configure the device with exactly these settings.
  /// @details Blocks the server until it returns, so keep it short. On
  /// failure the device stays closed and open() may be called again.
  /// @param settings The client's HELLO.
  /// @param detail Set to a human-readable reason on failure.
  /// @return 0 when configured, else an ERROR code (kErrorBadSettings for
  /// settings the device cannot run).
  virtual uint32_t open(const Hello &settings, std::string &detail) = 0;

  /// @brief Stream until stop(). Called once after each successful open().
  /// @details Pushes reference (A) samples into buffer1 and surveillance (B)
  /// samples into buffer2 in pairs, holding buffer1's then buffer2's lock, so
  /// both always hold the same number of samples.
  /// @param buffer1 Reference channel.
  /// @param buffer2 Surveillance channel.
  /// @param detail Set to a human-readable reason on failure.
  /// @return 0 after stop(), else kErrorDeviceError.
  virtual uint32_t run(IqData *buffer1, IqData *buffer2, std::string &detail) = 0;

  /// @brief Make run() return within 1 s and a retune() in progress as soon as
  /// it can, and release the device, so that open() can be called again.
  /// Thread-safe; harmless when not running.
  virtual void stop() = 0;

  /// @brief False while run() is still starting the device and retune() would
  /// be refused: the server holds a TUNE until it is true.
  virtual bool ready() const { return true; }

  /// @brief Live retune while run() is active. May take its time.
  /// @param fc Centre frequency (Hz).
  /// @param gainReductionA Gain reduction for tuner A (dB).
  /// @param gainReductionB Gain reduction for tuner B (dB).
  /// @param lnaState LNA state, shared by both tuners.
  /// @return True if applied. Either way fc() then returns the frequency the
  /// device is on: a retune can fail after it changed that.
  virtual bool retune(uint32_t fc, int gainReductionA, int gainReductionB,
    int lnaState) = 0;

  /// @brief Sample rate actually running (Hz), sent as DATA.fs.
  virtual uint32_t fs() const = 0;

  /// @brief Centre frequency tuned (Hz), sent as DATA.fc.
  virtual uint32_t fc() const = 0;

  /// @brief Overload state and counts, the peak level since the previous call,
  /// and the samples lost.
  virtual DeviceStatus status() = 0;
};

} // namespace iqstream

#endif
