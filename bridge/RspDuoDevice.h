/// @file RspDuoDevice.h
/// @class RspDuoDevice
/// @brief Serves an SDRplay RSPduo through blah2's own RspDuo class.
/// @details open() builds an RspDuo with exactly the client's HELLO and runs
/// its start(); run() is its process(), which the device thread follows with
/// RspDuo::stop() once stop() has halted it, so the next client can open the
/// device again in the same process. Where RspDuo would exit the process, its
/// fatal handler throws instead and the failure becomes an ERROR code. RspDuo
/// keeps its state in globals, so a process has at most one RspDuoDevice.

#ifndef RSPDUODEVICE_H
#define RSPDUODEVICE_H

#include "capture/network/IqDevice.h"
#include "capture/rspduo/RspDuo.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <stdint.h>
#include <string>

class RspDuoDevice : public iqstream::IqDevice
{
public:
  /// @brief Constructor. Sets RspDuo's fatal handler.
  /// @param verbose Passed to RspDuo: log sample peaks once a second.
  explicit RspDuoDevice(bool verbose = false);

  /// @brief Destructor. Clears RspDuo's fatal handler.
  ~RspDuoDevice() override;

  RspDuoDevice(const RspDuoDevice &) = delete;
  RspDuoDevice &operator=(const RspDuoDevice &) = delete;

  /// @return "rspduo".
  const char *source() const override { return "rspduo"; }

  /// @brief Load SDRplay's API, open it, check its version and look for an
  /// RSPduo, then close everything again.
  /// @param detail Set to the reason on failure.
  /// @return 0, kErrorApiMissing, kErrorApiError or kErrorNoDevice.
  uint32_t probe(std::string &detail) override;

  /// @brief Check the settings against RspDuo's limits, then build an RspDuo
  /// with them and run its start(): open the API, select the RSPduo in
  /// dual-tuner mode, stage the tuner parameters.
  /// @param settings The client's HELLO.
  /// @param detail Set to the reason on failure.
  /// @return 0, kErrorBadSettings, or kErrorDeviceError if RspDuo gave up.
  uint32_t open(const iqstream::Hello &settings, std::string &detail) override;

  /// @brief RspDuo::process() until stop(), then RspDuo::stop().
  /// @param buffer1 Reference channel (tuner A).
  /// @param buffer2 Surveillance channel (tuner B).
  /// @param detail Set to the reason on failure.
  /// @return 0 after stop(), else kErrorDeviceError.
  uint32_t run(IqData *buffer1, IqData *buffer2, std::string &detail) override;

  /// @brief Halt RspDuo::process(); release the device here if run() has not
  /// taken it yet.
  void stop() override;

  /// @brief RspDuo::is_ready().
  bool ready() const override { return radio && radio->is_ready(); }

  /// @brief RspDuo::retune() while run() is active.
  bool retune(uint32_t fc, int gainReductionA, int gainReductionB,
    int lnaState) override;

  /// @brief The HELLO's fs.
  uint32_t fs() const override { return runningFs.load(); }

  /// @brief The HELLO's fc, or the last one retune() applied, also when it
  /// then failed on a gain.
  uint32_t fc() const override { return runningFc.load(); }

  /// @brief RspDuo's overload state, onset counts and lost samples since
  /// open(), and peak level since the previous call.
  iqstream::DeviceStatus status() override;

private:
  enum class Phase
  {
    /// @brief Nothing of the device is held.
    Closed,
    /// @brief open() succeeded; run() has not started.
    Open,
    /// @brief run() owns the device.
    Running
  };

  /// @brief Turn what RspDuo or SDRplay's API reported into an ERROR detail.
  static std::string failure_detail(const std::string &what);

  bool verbose;

  /// @brief RspDuo's saveIq flag, always false: the bridge records nothing.
  bool saveIq = false;

  /// @brief Guards phase and every RspDuo call that touches the device.
  std::mutex mutex;
  Phase phase = Phase::Closed;

  /// @brief The current RspDuo. Replaced only by open(), so status() can
  /// read it from the server's pump thread until the session is over.
  std::unique_ptr<RspDuo> radio;

  std::atomic<bool> stopRequested{false};
  std::atomic<uint32_t> runningFs{0};
  std::atomic<uint32_t> runningFc{0};

  /// @brief RspDuo's onset counts and lost samples when this session opened
  /// (RspDuo counts from process start).
  unsigned long overloadBaseA = 0;
  unsigned long overloadBaseB = 0;
  uint64_t lostBase = 0;
};

#endif
