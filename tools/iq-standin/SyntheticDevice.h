/// @file SyntheticDevice.h
/// @class SyntheticDevice
/// @brief An IqDevice that streams a SyntheticScene in real time, at the
/// sample rate and centre frequency the client asks for.
/// @details run() generates about 1 ms of both channels at a time and pushes
/// each block when its last sample is due: a block ending at sample k is due
/// at start + k / fs on the steady clock, an absolute schedule, so the rate
/// never drifts however long it runs. Falling behind is logged once.
/// More than 1 s behind (a stalled process, a sleeping machine), it resumes
/// from now instead of bursting the backlog into the server's 1 s buffers.
///
/// With repeatSecond, run() works out the first second once and plays it over
/// and over, for about the CPU a radio takes. A whole-Hz Doppler carries on
/// across the seam; the target is missing for its delay once a second.
///
/// Every open() restarts the scene from the seed, so each session streams
/// the same samples. Gains and LNA state are accepted and ignored; a retune
/// only changes the fc reported.

#ifndef SYNTHETICDEVICE_H
#define SYNTHETICDEVICE_H

#include "SyntheticScene.h"
#include "capture/network/IqDevice.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

class SyntheticDevice : public iqstream::IqDevice
{
public:
  /// @brief Highest sample rate a HELLO may ask for (Hz).
  static constexpr uint32_t kMaxFs = 20000000;

  /// @brief Constructor.
  /// @param settings The scene every session streams.
  /// @param repeatSecond Repeat its first second.
  explicit SyntheticDevice(const SceneSettings &settings, bool repeatSecond = false);

  const char *source() const override { return "synthetic"; }

  /// @brief Accept any fs in (0, kMaxFs] at which the target's Doppler is
  /// below fs / 2, and start a new scene.
  uint32_t open(const iqstream::Hello &settings, std::string &detail) override;

  uint32_t run(IqData *buffer1, IqData *buffer2, std::string &detail) override;

  void stop() override;

  /// @brief Always applied: fc() reports the new frequency.
  bool retune(uint32_t fc, int gainReductionA, int gainReductionB,
    int lnaState) override;

  uint32_t fs() const override { return rate.load(); }

  uint32_t fc() const override { return frequency.load(); }

  /// @brief Never overloaded; the peaks are those of the samples generated
  /// since the previous call, full scale 32767 as for the RSPduo.
  iqstream::DeviceStatus status() override;

private:
  SceneSettings settings;
  bool repeatSecond;
  std::unique_ptr<SyntheticScene> scene;
  std::atomic<uint32_t> rate{0};
  std::atomic<uint32_t> frequency{0};

  std::mutex stopMutex;
  std::condition_variable stopSignal;
  bool stopping = false;

  std::mutex peakMutex;
  /// @brief Largest |I| or |Q| since the previous status(); -1 for none.
  double peakA = -1.0;
  double peakB = -1.0;
};

#endif
