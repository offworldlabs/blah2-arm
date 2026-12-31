#include "SyntheticDevice.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <iostream>
#include <sstream>
#include <vector>

namespace
{

using Clock = std::chrono::steady_clock;

/// @brief Longest sleep before the clock is read again. Whole milliseconds:
/// on Windows libc++ cuts a timed wait down to them, so waiting until the
/// next block, under 1 ms away, would not sleep at all and keep a core busy.
constexpr std::chrono::milliseconds kSleep{4};

/// @brief Late by more than this, the device says once that it cannot keep up.
constexpr std::chrono::milliseconds kLateLog{100};

/// @brief Late by more than the server's capture buffers hold, it skips ahead.
constexpr std::chrono::seconds kMaxLate{1};

/// @brief Full scale of an int16 sample, as RspDuo reports its peaks.
constexpr double kFullScale = 32767.0;

/// @brief Time that samples take at fs, exact to the nanosecond for any
/// count: whole seconds and the remainder are converted apart.
Clock::duration duration_of(uint64_t samples, uint32_t fs)
{
  const uint64_t whole = samples / fs;
  const uint64_t rest = samples % fs;
  return std::chrono::duration_cast<Clock::duration>(
    std::chrono::seconds(whole) + std::chrono::nanoseconds(rest * 1000000000ull / fs));
}

std::string format_number(double value)
{
  std::ostringstream out;
  out << value;
  return out.str();
}

double peak_dbfs(double peak)
{
  if (peak <= 0.0)
    return -200.0;
  return std::max(-200.0, 20.0 * std::log10(peak / kFullScale));
}

void log_line(const std::string &line)
{
  std::cerr << "iq-standin: " << line << std::endl;
}

} // namespace

SyntheticDevice::SyntheticDevice(const SceneSettings &_settings, bool _repeatSecond)
  : settings(_settings), repeatSecond(_repeatSecond)
{
}

uint32_t SyntheticDevice::open(const iqstream::Hello &hello, std::string &detail)
{
  if (hello.fs == 0 || hello.fs > kMaxFs)
  {
    detail = "sample rate " + std::to_string(hello.fs) + " Hz is outside 1 Hz to "
      + std::to_string(kMaxFs) + " Hz";
    return iqstream::kErrorBadSettings;
  }
  if (std::abs(settings.dopplerHz) >= hello.fs / 2.0)
  {
    detail = "target Doppler " + format_number(settings.dopplerHz)
      + " Hz is not inside +-fs/2 at fs " + std::to_string(hello.fs) + " Hz";
    return iqstream::kErrorBadSettings;
  }
  scene = std::make_unique<SyntheticScene>(settings, hello.fs);
  rate.store(hello.fs);
  frequency.store(hello.fc);
  {
    std::lock_guard<std::mutex> lock(peakMutex);
    peakA = -1.0;
    peakB = -1.0;
  }
  // Cleared here rather than in run(): a stop() that lands before the device
  // thread reaches run() must still stop it.
  std::lock_guard<std::mutex> lock(stopMutex);
  stopping = false;
  return 0;
}

uint32_t SyntheticDevice::run(IqData *buffer1, IqData *buffer2, std::string &detail)
{
  (void)detail;
  const uint32_t fs = rate.load();
  // About 1 ms a block; those that came due during a sleep follow at once.
  const uint32_t block = std::max<uint32_t>(1, fs / 1000);
  std::vector<std::complex<double>> reference(block);
  std::vector<std::complex<double>> surveillance(block);
  std::vector<std::complex<float>> secondA(repeatSecond ? fs : 0);
  std::vector<std::complex<float>> secondB(secondA.size());
  for (uint32_t done = 0; done < secondA.size();)
  {
    const uint32_t n = std::min(block, fs - done);
    scene->generate(reference.data(), surveillance.data(), n);
    std::copy_n(reference.begin(), n, secondA.begin() + done);
    std::copy_n(surveillance.begin(), n, secondB.begin() + done);
    done += n;
  }
  Clock::time_point start = Clock::now();
  uint64_t generated = 0;
  bool reportedLate = false;

  for (;;)
  {
    if (!repeatSecond)
      scene->generate(reference.data(), surveillance.data(), block);
    for (uint32_t i = 0; i < block && repeatSecond; i++)
    {
      reference[i] = secondA[(generated + i) % fs];
      surveillance[i] = secondB[(generated + i) % fs];
    }
    generated += block;
    double blockPeakA = 0.0;
    double blockPeakB = 0.0;
    for (uint32_t i = 0; i < block; i++)
    {
      blockPeakA = std::max({blockPeakA, std::abs(reference[i].real()),
        std::abs(reference[i].imag())});
      blockPeakB = std::max({blockPeakB, std::abs(surveillance[i].real()),
        std::abs(surveillance[i].imag())});
    }

    // Due when its last sample would have been captured.
    const Clock::time_point due = start + duration_of(generated, fs);
    {
      std::unique_lock<std::mutex> lock(stopMutex);
      while (!stopping && Clock::now() < due)
        stopSignal.wait_for(lock, kSleep);
      if (stopping)
        return 0;
    }
    const Clock::duration late = Clock::now() - due;
    if (late > kLateLog && !reportedLate)
    {
      log_line("generating at " + std::to_string(fs) + " Hz fell "
        + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(late).count())
        + " ms behind real time; later delays are not logged");
      reportedLate = true;
    }
    if (late > kMaxLate)
      start += late;

    buffer1->lock();
    buffer2->lock();
    for (uint32_t i = 0; i < block; i++)
    {
      buffer1->push_back(reference[i]);
      buffer2->push_back(surveillance[i]);
    }
    buffer2->unlock();
    buffer1->unlock();

    std::lock_guard<std::mutex> lock(peakMutex);
    peakA = std::max(peakA, blockPeakA);
    peakB = std::max(peakB, blockPeakB);
  }
}

void SyntheticDevice::stop()
{
  {
    std::lock_guard<std::mutex> lock(stopMutex);
    stopping = true;
  }
  stopSignal.notify_all();
}

bool SyntheticDevice::retune(uint32_t fc, int gainReductionA, int gainReductionB,
  int lnaState)
{
  (void)gainReductionA;
  (void)gainReductionB;
  (void)lnaState;
  frequency.store(fc);
  return true;
}

iqstream::DeviceStatus SyntheticDevice::status()
{
  iqstream::DeviceStatus result;
  std::lock_guard<std::mutex> lock(peakMutex);
  result.peakDbfsA = peak_dbfs(peakA);
  result.peakDbfsB = peak_dbfs(peakB);
  peakA = -1.0;
  peakB = -1.0;
  return result;
}
