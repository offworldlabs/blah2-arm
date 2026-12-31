/// @file SyntheticScene.h
/// @class SyntheticScene
/// @brief A synthetic passive radar scene: a reference channel of
/// band-limited noise, and a surveillance channel that holds the reference
/// (the direct path), one delayed and Doppler-shifted copy of it (the target)
/// and independent receiver noise.
/// @details Sample n of each channel, with x the reference:
///
///   reference[n]    = x[n]
///   surveillance[n] = gDirect x[n] + gTarget x[n - D] exp(j 2 pi fD n / fs)
///                     + noise[n]
///
/// x is complex Gaussian noise through a linear-phase low-pass FIR, so its
/// spectrum fills the middle 70% of the band; each I and Q has an RMS of
/// kReferenceRms. The noise is white complex Gaussian at kNoiseDb. Every
/// level is a power relative to the reference's.
///
/// That surveillance channel puts the target at delay +D and Doppler +fD in
/// blah2's ambiguity map: Ambiguity::process() correlates each batch as
/// sum surveillance[n + k] conj(reference[n]), so x[n - D] peaks at delay D,
/// and its forward Doppler FFT across batches puts exp(+j 2 pi fD t) at +fD.
///
/// The output depends only on the settings, fs and how many samples came
/// before, never on how the samples are split into generate() calls: the
/// reference and the noise draw from separate generators, and the Doppler
/// phase is re-derived from the absolute sample index at every call, so it
/// is continuous over the whole stream. The stream is stationary from its
/// first sample: the filter and the target's delay line are primed first.

#ifndef SYNTHETICSCENE_H
#define SYNTHETICSCENE_H

#include <complex>
#include <random>
#include <stdint.h>
#include <vector>

struct SceneSettings
{
  /// @brief Target delay behind the direct path (samples).
  uint32_t delaySamples = 60;
  /// @brief Target Doppler shift (Hz).
  double dopplerHz = 120.0;
  /// @brief Target power relative to the reference (dB).
  double targetDb = -70.0;
  /// @brief Direct path power relative to the reference (dB).
  double directDb = -10.0;
  /// @brief Seed of both noise generators.
  uint64_t seed = 1;
};

class SyntheticScene
{
public:
  using Complex = std::complex<double>;

  /// @brief RMS of each of the reference's I and Q, in int16 counts:
  /// -18 dBFS, so a peak at full scale is an 8-sigma event (about once in
  /// 10^15 values) and nothing clips at the default levels.
  static constexpr double kReferenceRms = 4096.0;

  /// @brief Surveillance receiver noise relative to the reference (dB).
  static constexpr double kNoiseDb = -40.0;

  /// @brief Taps of the reference's low-pass filter.
  static constexpr int kTaps = 63;

  /// @brief The filter's -6 dB point, as a fraction of fs on each side of
  /// the centre: the reference occupies about +-0.35 fs.
  static constexpr double kCutoff = 0.35;

  /// @brief Longest target delay (samples).
  static constexpr uint32_t kMaxDelaySamples = 1000000;

  /// @brief Lowest level accepted for the target and the direct path (dB).
  static constexpr double kMinLevelDb = -200.0;

  /// @brief Highest level accepted for the target and the direct path (dB).
  static constexpr double kMaxLevelDb = 0.0;

  /// @brief Constructor. Primes the filter and the delay line.
  /// @param settings Target, direct path and seed.
  /// @param fs Sample rate (Hz), non-zero.
  SyntheticScene(const SceneSettings &settings, uint32_t fs);

  /// @brief Generate the next n samples of both channels.
  /// @param reference Receives n reference samples.
  /// @param surveillance Receives n surveillance samples.
  /// @param n Number of samples.
  void generate(Complex *reference, Complex *surveillance, uint32_t n);

private:
  /// @brief Two independent standard normal values, from Marsaglia's polar
  /// method. The halves of one 64-bit draw are the two uniforms.
  static void gaussian_pair(std::mt19937_64 &random, double &a, double &b);

  /// @brief The next n reference samples, into refI and refQ.
  void filter_reference(uint32_t n);

  /// @brief Doppler phase at an absolute sample index, in cycles in [0, 1).
  double doppler_cycles(uint64_t index) const;

  uint32_t fs;
  double dopplerHz;
  uint32_t delay;
  double directGain;
  double targetGain;
  double noiseRms;

  std::mt19937_64 referenceRandom;
  std::mt19937_64 noiseRandom;

  /// @brief Filter taps scaled to the reference's RMS.
  std::vector<double> taps;
  /// @brief Filter input: kTaps - 1 samples of history, then the new ones.
  std::vector<double> whiteI;
  std::vector<double> whiteQ;
  /// @brief Filter output of the current call.
  std::vector<double> refI;
  std::vector<double> refQ;

  /// @brief The last delay reference samples, oldest at delayPos.
  std::vector<Complex> delayLine;
  size_t delayPos = 0;

  /// @brief Doppler rotation per sample.
  Complex rotation;
  /// @brief Samples generated so far.
  uint64_t index = 0;
};

#endif
