#include "Interpolate.h"
#include <iostream>
#include <vector>
#include <cmath>
#include <stdint.h>
#include <algorithm>

// Fit a parabola through three SNRs around a peak (s[1] >= s[0], s[2]) and
// return the peak's offset from the middle bin, in bins, and its height. False
// when the fit is undefined: a flat top gives 0/0 and a zero-magnitude cell
// gives -inf, and either would put NaN into the detection JSON.
static bool parabolic_peak(const double s[3], double &offset, double &peak)
{
  const double denominator = s[0] - 2 * s[1] + s[2];
  if (!std::isfinite(s[0]) || !std::isfinite(s[1]) || !std::isfinite(s[2])
      || denominator == 0)
  {
    return false;
  }
  offset = (s[0] - s[2]) / (2 * denominator);
  peak = s[1] - ((s[0] - s[2]) * offset) / 4;
  return std::isfinite(offset) && std::isfinite(peak);
}

// constructor
Interpolate::Interpolate(bool _doDelay, bool _doDoppler)
{
  // input
  doDelay = _doDelay;
  doDoppler = _doDoppler;
}

Interpolate::~Interpolate()
{
}

std::unique_ptr<Detection> Interpolate::process(Detection *x, Map<std::complex<double>> *y)
{ 
  // store detections temporarily
  std::vector<double> delay, doppler, snr;
  delay = x->get_delay();
  doppler = x->get_doppler();
  snr = x->get_snr();

  // interpolate data
  double intDelay, intDoppler, intSnrDelay, intSnrDoppler, intSnr[3];
  std::vector<double> delay2, doppler2, snr2;
  std::deque<int> indexDelay = y->delay;
  std::deque<double> indexDoppler = y->doppler;

  // loop over every detection
  for (size_t i = 0; i < snr.size(); i++)
  {
    // initialise interpolated values for bool flags
    intDelay = delay[i];
    intDoppler = doppler[i];
    intSnrDelay = snr[i];
    intSnrDoppler = snr[i];
    // interpolate in delay
    if (doDelay)
    {
      // check not on boundary
      if (delay[i] == indexDelay[0] || delay[i] == indexDelay.back())
      {
        continue;
      }
      intSnr[0] = (double)10*std::log10(std::abs(y->data[y->doppler_hz_to_bin(doppler[i])][delay[i]-1-indexDelay[0]]))-y->noisePower;
      intSnr[1] = (double)10*std::log10(std::abs(y->data[y->doppler_hz_to_bin(doppler[i])][delay[i]-indexDelay[0]]))-y->noisePower;
      intSnr[2] = (double)10*std::log10(std::abs(y->data[y->doppler_hz_to_bin(doppler[i])][delay[i]+1-indexDelay[0]]))-y->noisePower;
      // check detection has peak SNR of neighbours
      if (intSnr[1] < intSnr[0] || intSnr[1] < intSnr[2])
      {
          continue;
      }
      if (parabolic_peak(intSnr, intDelay, intSnrDelay))
      {
        intDelay = delay[i] + intDelay;
      }
      else
      {
        intDelay = delay[i];
        intSnrDelay = snr[i];
      }
    }
    // interpolate in Doppler
    if (doDoppler)
    {
      // check not on boundary
      if (doppler[i] == indexDoppler[0] || doppler[i] == indexDoppler.back())
      {
        continue;
      }
      intSnr[0] = (double)10*std::log10(std::abs(y->data[y->doppler_hz_to_bin(doppler[i])-1][delay[i]-indexDelay[0]]))-y->noisePower;
      intSnr[1] = (double)10*std::log10(std::abs(y->data[y->doppler_hz_to_bin(doppler[i])][delay[i]-indexDelay[0]]))-y->noisePower;
      intSnr[2] = (double)10*std::log10(std::abs(y->data[y->doppler_hz_to_bin(doppler[i])+1][delay[i]-indexDelay[0]]))-y->noisePower;
      // check detection has peak SNR of neighbours
      if (intSnr[1] < intSnr[0] || intSnr[1] < intSnr[2])
      {
          continue;
      }
      if (parabolic_peak(intSnr, intDoppler, intSnrDoppler))
      {
        intDoppler = doppler[i] + ((indexDoppler[1]-indexDoppler[0])*intDoppler);
      }
      else
      {
        intDoppler = doppler[i];
        intSnrDoppler = snr[i];
      }
    }
    const double intSnr2 = std::max(std::max(intSnrDelay, intSnrDoppler), snr[i]);
    // JSON has no NaN or infinity, so one non-finite value would leave the
    // three arrays out of step. A map cell of exactly zero makes the map's
    // noise floor -inf and the CFAR SNR +inf (Map::set_metrics), which no fit
    // can repair: skip such a detection rather than emit it.
    if (!std::isfinite(intDelay) || !std::isfinite(intDoppler)
        || !std::isfinite(intSnr2))
    {
      continue;
    }
    // store interpolated detections
    delay2.push_back(intDelay);
    doppler2.push_back(intDoppler);
    snr2.push_back(intSnr2);
  }

  // create detection
  return std::make_unique<Detection>(delay2, doppler2, snr2);
}
