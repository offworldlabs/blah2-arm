#include "SyntheticScene.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace
{

constexpr double kTwoPi = 2.0 * std::numbers::pi;

static_assert(SyntheticScene::kTaps % 2 == 1, "the filter is symmetric about one tap");

/// @brief Index of the filter's centre tap.
constexpr int kMiddle = (SyntheticScene::kTaps - 1) / 2;

/// @brief Samples filtered per pass over the taps: 8 KiB of each of I and Q.
constexpr uint32_t kFilterBlock = 1024;

double amplitude(double db)
{
  return std::pow(10.0, db / 20.0);
}

} // namespace

SyntheticScene::SyntheticScene(const SceneSettings &settings, uint32_t _fs)
  : fs(_fs), dopplerHz(settings.dopplerHz), delay(settings.delaySamples),
    directGain(amplitude(settings.directDb)),
    targetGain(amplitude(settings.targetDb)),
    noiseRms(kReferenceRms * amplitude(kNoiseDb))
{
  if (fs == 0)
    throw std::invalid_argument("the sample rate must be non-zero");
  if (delay > kMaxDelaySamples)
    throw std::invalid_argument("the target delay is too long");

  // One generator per channel, each from its own fixed seed sequence, so the
  // reference never depends on how many noise values were drawn before it.
  const uint32_t seedLow = static_cast<uint32_t>(settings.seed);
  const uint32_t seedHigh = static_cast<uint32_t>(settings.seed >> 32);
  std::seed_seq referenceSeed{seedLow, seedHigh, 1u};
  std::seed_seq noiseSeed{seedLow, seedHigh, 2u};
  referenceRandom.seed(referenceSeed);
  noiseRandom.seed(noiseSeed);

  // Windowed-sinc low-pass, Blackman window: -6 dB at kCutoff, the stopband
  // more than 70 dB down from kCutoff + 0.05. Scaled to unit energy, white
  // input of unit variance comes out at unit variance, then to the reference
  // RMS. Built for one half and mirrored, so it is exactly symmetric.
  taps.resize(kTaps);
  double energy = 0.0;
  for (int k = 0; k <= kMiddle; k++)
  {
    const double t = k - kMiddle;
    const double ideal = t == 0 ? 2.0 * kCutoff
      : std::sin(kTwoPi * kCutoff * t) / (std::numbers::pi * t);
    const double window = 0.42 - 0.5 * std::cos(kTwoPi * k / (kTaps - 1))
      + 0.08 * std::cos(2.0 * kTwoPi * k / (kTaps - 1));
    taps[k] = ideal * window;
    taps[kTaps - 1 - k] = taps[k];
  }
  for (const double tap : taps)
    energy += tap * tap;
  const double scale = kReferenceRms / std::sqrt(energy);
  for (double &tap : taps)
    tap *= scale;

  // Prime the filter's history, then fill the delay line with the delay
  // reference samples that precede the first one sent: the target is there
  // from sample 0 and the stream starts stationary.
  whiteI.resize(kTaps - 1);
  whiteQ.resize(kTaps - 1);
  for (int i = 0; i < kTaps - 1; i++)
    gaussian_pair(referenceRandom, whiteI[i], whiteQ[i]);
  if (delay > 0)
  {
    filter_reference(delay);
    delayLine.resize(delay);
    for (uint32_t i = 0; i < delay; i++)
      delayLine[i] = Complex(refI[i], refQ[i]);
  }

  rotation = std::polar(1.0, kTwoPi * dopplerHz / fs);
}

void SyntheticScene::gaussian_pair(std::mt19937_64 &random, double &a, double &b)
{
  for (;;)
  {
    const uint64_t bits = random();
    const double u = static_cast<int32_t>(static_cast<uint32_t>(bits >> 32)) * 0x1p-31;
    const double v = static_cast<int32_t>(static_cast<uint32_t>(bits)) * 0x1p-31;
    const double s = u * u + v * v;
    if (s >= 1.0 || s == 0.0)
      continue;
    const double f = std::sqrt(-2.0 * std::log(s) / s);
    a = u * f;
    b = v * f;
    return;
  }
}

void SyntheticScene::filter_reference(uint32_t n)
{
  const size_t history = kTaps - 1;
  whiteI.resize(history + n);
  whiteQ.resize(history + n);
  for (uint32_t i = 0; i < n; i++)
    gaussian_pair(referenceRandom, whiteI[history + i], whiteQ[history + i]);

  // out[i] = sum over k of taps[k] in[i + history - k]. Tap pairs k and
  // history - k share a value, so each pair costs one product. The loops run
  // tap by tap over a block small enough to stay in L1, so the inner loop has
  // no reduction and vectorises; each output sums in a fixed order.
  refI.resize(n);
  refQ.resize(n);
  for (uint32_t begin = 0; begin < n; begin += kFilterBlock)
  {
    const uint32_t count = std::min(kFilterBlock, n - begin);
    const double *inI = whiteI.data() + begin;
    const double *inQ = whiteQ.data() + begin;
    double *outI = refI.data() + begin;
    double *outQ = refQ.data() + begin;
    const double centre = taps[kMiddle];
    for (uint32_t i = 0; i < count; i++)
    {
      outI[i] = centre * inI[i + kMiddle];
      outQ[i] = centre * inQ[i + kMiddle];
    }
    for (int k = 0; k < kMiddle; k++)
    {
      const double tap = taps[k];
      const double *lateI = inI + history - k;
      const double *lateQ = inQ + history - k;
      const double *earlyI = inI + k;
      const double *earlyQ = inQ + k;
      for (uint32_t i = 0; i < count; i++)
      {
        outI[i] += tap * (lateI[i] + earlyI[i]);
        outQ[i] += tap * (lateQ[i] + earlyQ[i]);
      }
    }
  }

  // The newest inputs are the next call's history.
  std::copy(whiteI.begin() + n, whiteI.begin() + n + history, whiteI.begin());
  std::copy(whiteQ.begin() + n, whiteQ.begin() + n + history, whiteQ.begin());
}

double SyntheticScene::doppler_cycles(uint64_t at) const
{
  // fD at / fs, taken as fD q + fD r / fs with at = q fs + r, so no product
  // grows with the stream: days in, the phase is as exact as at the start.
  const uint64_t q = at / fs;
  const uint64_t r = at % fs;
  const double cycles = std::fmod(dopplerHz * static_cast<double>(q), 1.0)
    + dopplerHz * static_cast<double>(r) / fs;
  return cycles - std::floor(cycles);
}

void SyntheticScene::generate(Complex *reference, Complex *surveillance, uint32_t n)
{
  filter_reference(n);

  // The phasor starts from the exact phase of this block's first sample and
  // turns by one rotation per sample. Complex products are written out: the
  // std::complex operator goes through a library call for inf/NaN handling.
  const Complex start = std::polar(1.0, kTwoPi * doppler_cycles(index));
  double phaseI = start.real();
  double phaseQ = start.imag();
  const double rotI = rotation.real();
  const double rotQ = rotation.imag();
  for (uint32_t i = 0; i < n; i++)
  {
    const Complex x(refI[i], refQ[i]);
    Complex delayed = x;
    if (delay > 0)
    {
      delayed = delayLine[delayPos];
      delayLine[delayPos] = x;
      if (++delayPos == delay)
        delayPos = 0;
    }
    double noiseI, noiseQ;
    gaussian_pair(noiseRandom, noiseI, noiseQ);

    const double targetI = delayed.real() * phaseI - delayed.imag() * phaseQ;
    const double targetQ = delayed.real() * phaseQ + delayed.imag() * phaseI;
    reference[i] = x;
    surveillance[i] = Complex(
      directGain * x.real() + targetGain * targetI + noiseRms * noiseI,
      directGain * x.imag() + targetGain * targetQ + noiseRms * noiseQ);

    const double nextI = phaseI * rotI - phaseQ * rotQ;
    phaseQ = phaseI * rotQ + phaseQ * rotI;
    phaseI = nextI;
  }
  index += n;
}
