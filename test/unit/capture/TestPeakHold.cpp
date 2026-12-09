// The peak readout must show a negative full-scale sample. |-32768| does not
// fit a short; the old code cast it back and got -32768, which lost to every
// other sample, so a clip at negative full scale never reached the dBFS meter.

#include "capture/rspduo/PeakHold.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

static int failures = 0;

static void require(bool condition, const char* message)
{
  std::printf("%-62s %s\n", message, condition ? "ok" : "FAIL");
  if (!condition) failures++;
}

// What the callbacks did before.
static short old_peak(const short *xi, const short *xq, unsigned int n)
{
  short peak = 0;
  for (unsigned int i = 0; i < n; i++)
    peak = std::max({peak, (short)std::abs(xi[i]), (short)std::abs(xq[i])});
  return peak;
}

int main()
{
  const short xi[4] = {100, -32768, 50, -7};
  const short xq[4] = {-200, 30, 1000, 4};
  std::printf("old code reports %d for a block holding -32768\n", old_peak(xi, xq, 4));
  require(block_peak_magnitude(xi, xq, 4) == 32767, "a -32768 sample reads as full scale");

  const short qi[3] = {10, -20, 30};
  const short qq[3] = {-32768, 5, 6};
  require(block_peak_magnitude(qi, qq, 3) == 32767, "on Q as well as I");

  const short pi[3] = {-1234, 999, 32767};
  const short pq[3] = {0, -32767, 2};
  require(block_peak_magnitude(pi, pq, 3) == 32767, "+32767 and -32767 read as full scale");

  const short ni[2] = {-300, 120};
  const short nq[2] = {250, -299};
  require(block_peak_magnitude(ni, nq, 2) == 300, "ordinary blocks are unchanged");
  require(block_peak_magnitude(ni, nq, 0) == 0, "an empty block is 0");

  std::printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
