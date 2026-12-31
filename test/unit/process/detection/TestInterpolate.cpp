/// @file TestInterpolate.cpp
/// @brief Unit test for Interpolate.cpp.
/// @details Interpolate fits a parabola through each detection and its two
/// neighbours, in delay and then in Doppler, and reports the higher fitted
/// peak. The Doppler fit must not overwrite the delay fit's result, and a fit
/// that is undefined (flat top, zero-magnitude neighbour) must not put NaN
/// into the detection, because rapidjson cannot write NaN and the detection
/// JSON loses or corrupts that value.

#include <catch2/catch_test_macros.hpp>

#include "data/Detection.h"
#include "data/Map.h"
#include "process/detection/Interpolate.h"

#include <cmath>
#include <complex>
#include <memory>
#include <rapidjson/document.h>

namespace
{

// A 5 x 5 map around delay 12, Doppler 0, every cell magnitude 100. The
// detection sits in the middle; each test sets its neighbours. Cell levels
// are 10*log10(|z|) - noisePower with noisePower 0.
struct Fixture
{
  Map<std::complex<double>> map{5, 5};
  Fixture()
  {
    map.delay = {10, 11, 12, 13, 14};
    map.doppler = {-4, -2, 0, 2, 4};
    map.noisePower = 0;
    for (auto &row : map.data)
      for (auto &cell : row) cell = 100;
    map.data[2][2] = 1000;
  }
  std::unique_ptr<Detection> run(double cfarSnr)
  {
    Detection in(12.0, 0.0, cfarSnr);
    Interpolate interpolate(true, true);
    return interpolate.process(&in, &map);
  }
};

// The JSON must parse and carry one value per detection in every array.
// rapidjson writes nothing for a NaN, so a NaN delay leaves the delay array
// short (or, with several detections, a stray comma makes it unparseable).
bool json_ok(Detection &d)
{
  rapidjson::Document doc;
  doc.Parse(d.to_json_km(1000, 2000000).c_str());
  if (doc.HasParseError()) return false;
  const rapidjson::SizeType n = d.get_nDetections();
  return doc["delay"].Size() == n && doc["doppler"].Size() == n
      && doc["snr"].Size() == n;
}

} // namespace

/// @details Asymmetric delay neighbours give a fitted peak above the middle
/// cell; symmetric Doppler neighbours give exactly the middle cell. The
/// reported SNR must be the delay fit's (about 30.93), not the Doppler fit's
/// (30), which the Doppler step used to overwrite it with.
TEST_CASE("Delay_Fit_Peak_Survives_The_Doppler_Fit", "[interpolate]")
{
  Fixture f;
  f.map.data[2][1] = 100; // delay 11: 20
  f.map.data[2][3] = 800; // delay 13: 29.03
  std::unique_ptr<Detection> out = f.run(25.0);
  REQUIRE(out->get_nDetections() == 1);
  CHECK(out->get_snr()[0] > 30.5);
  CHECK(out->get_delay()[0] > 12.0);
}

/// @details A flat top in delay: the fit is 0/0. The detection is kept at its
/// own bin on that axis, with finite values and valid JSON.
TEST_CASE("Flat_Top_Gives_No_NaN", "[interpolate]")
{
  Fixture f;
  f.map.data[2][1] = 1000;
  f.map.data[2][3] = 1000;
  std::unique_ptr<Detection> out = f.run(25.0);
  REQUIRE(out->get_nDetections() == 1);
  CHECK(std::isfinite(out->get_delay()[0]));
  CHECK(std::isfinite(out->get_snr()[0]));
  CHECK(out->get_delay()[0] == 12.0);
  CHECK(json_ok(*out));
}

/// @details A zero-magnitude neighbour is -inf after the log, which made the
/// fit NaN.
TEST_CASE("Zero_Neighbour_Gives_No_NaN", "[interpolate]")
{
  Fixture f;
  f.map.data[2][1] = 0;
  std::unique_ptr<Detection> out = f.run(25.0);
  REQUIRE(out->get_nDetections() == 1);
  CHECK(std::isfinite(out->get_delay()[0]));
  CHECK(std::isfinite(out->get_snr()[0]));
  CHECK(json_ok(*out));
}

/// @details The same zero cell, with the noise floor computed as blah2 does
/// (Map::set_metrics) and the input SNR as CFAR computes it. The zero cell
/// makes the noise floor -inf and the SNR +inf, which no fit can repair: the
/// detection must be skipped, not emitted with a value JSON cannot hold.
TEST_CASE("Zero_Cell_With_Real_Noise_Floor_Keeps_Json_Valid", "[interpolate]")
{
  Fixture f;
  f.map.data[2][1] = 0;
  f.map.set_metrics();
  REQUIRE(std::isinf(f.map.noisePower));
  const double cfarSnr = 10 * std::log10(std::abs(f.map.data[2][2])) - f.map.noisePower;
  std::unique_ptr<Detection> out = f.run(cfarSnr);
  for (size_t i = 0; i < out->get_nDetections(); i++)
  {
    CHECK(std::isfinite(out->get_delay()[i]));
    CHECK(std::isfinite(out->get_doppler()[i]));
    CHECK(std::isfinite(out->get_snr()[i]));
  }
  CHECK(json_ok(*out));
}

/// @details The ordinary case is unchanged: symmetric neighbours on both axes
/// leave the detection where it is, at the middle cell's level.
TEST_CASE("Symmetric_Peak_Unchanged", "[interpolate]")
{
  Fixture f;
  std::unique_ptr<Detection> out = f.run(25.0);
  REQUIRE(out->get_nDetections() == 1);
  CHECK(out->get_delay()[0] == 12.0);
  CHECK(out->get_doppler()[0] == 0.0);
  CHECK(std::abs(out->get_snr()[0] - 30.0) < 1e-9);
  CHECK(json_ok(*out));
}
