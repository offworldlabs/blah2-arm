/// @file PeakHold.h
/// @brief Peak sample magnitude of one RSPduo callback block.

#ifndef PEAKHOLD_H
#define PEAKHOLD_H

#include <algorithm>
#include <cstdlib>

/// @brief Largest |I| or |Q| in a block, clamped to 32767.
/// @details Computed in int: |-32768| is 32768, which does not fit a short,
/// and casting it back gave -32768, so a negative full-scale sample (a clip)
/// lost to every other sample and never showed in the peak readout.
inline short block_peak_magnitude(const short *xi, const short *xq, unsigned int n)
{
  int peak = 0;
  for (unsigned int i = 0; i < n; i++)
  {
    peak = std::max({peak, std::abs(int(xi[i])), std::abs(int(xq[i]))});
  }
  return short(std::min(peak, 32767));
}

#endif
