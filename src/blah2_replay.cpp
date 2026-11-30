/// @file blah2_replay.cpp
/// @brief Runs IQ cache frames offline through blah2's processing chain.
/// @details Invariant: the chain below (construction order, thread counts,
/// stage order) must match src/blah2.cpp, or replay stops matching the live
/// output. See docs/iq-cache.md, "Replay reproduces the live output".

#include "data/IqData.h"
#include "data/Map.h"
#include "data/Detection.h"
#include "process/ambiguity/Ambiguity.h"
#include "process/clutter/WienerHopf.h"
#include "process/detection/CfarDetector1D.h"
#include "process/detection/Centroid.h"
#include "process/detection/DetectionConfig.h"
#include "process/detection/Interpolate.h"
#include "process/meta/FftLength.h"
#include "process/spectrum/SpectrumAnalyser.h"

#include <ryml/ryml.hpp>
#include <ryml/ryml_std.hpp>
#include <fftw3.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace
{

std::string read_file(const std::string &path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in)
  {
    throw std::runtime_error("cannot open " + path);
  }
  return std::string(std::istreambuf_iterator<char>(in), {});
}

bool write_file(const std::string &path, const std::string &text)
{
  std::ofstream out(path, std::ios::binary);
  out << text;
  return static_cast<bool>(out);
}

/// FNV-1a over the map's complex values, to compare two replays bit for bit.
uint64_t map_hash(const Map<std::complex<double>> &map)
{
  uint64_t h = 1469598103934665603ULL;
  for (const auto &row : map.data)
  {
    const auto *p = reinterpret_cast<const unsigned char *>(row.data());
    for (size_t i = 0; i < row.size() * sizeof(row[0]); i++)
    {
      h = (h ^ p[i]) * 1099511628211ULL;
    }
  }
  return h;
}

/// "<dir>/1764000000123.iq" -> 1764000000123
uint64_t timestamp_of(const std::string &path)
{
  const size_t slash = path.find_last_of('/');
  const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  return std::stoull(name.substr(0, name.find('.')));
}

}

int main(int argc, char **argv)
{
  if (argc < 4)
  {
    std::cerr << "usage: blah2_replay <config.yml> <outdir> <timestamp>.iq..." << std::endl;
    return 2;
  }
  const std::string outDir = argv[2];
  std::string contents = read_file(argv[1]);
  ryml::Tree tree = ryml::parse_in_arena(ryml::to_csubstr(contents));

  DetectionConfig detectionConfig;
  tree["process"]["detection"]["pfa"] >> detectionConfig.pfa;
  tree["process"]["detection"]["nGuard"] >> detectionConfig.nGuard;
  tree["process"]["detection"]["nTrain"] >> detectionConfig.nTrain;
  tree["process"]["detection"]["minDelay"] >> detectionConfig.minDelay;
  tree["process"]["detection"]["minDoppler"] >> detectionConfig.minDoppler;
  tree["process"]["detection"]["nCentroid"] >> detectionConfig.nCentroid;
  if (tree["process"]["detection"].has_child("maxReportedDoppler"))
  {
    tree["process"]["detection"]["maxReportedDoppler"] >> detectionConfig.maxReportedDoppler;
  }
  Ambiguity::DopplerWindow dopplerWindow = Ambiguity::DopplerWindow::None;
  if (tree["process"]["ambiguity"].has_child("dopplerWindow"))
  {
    std::string name;
    tree["process"]["ambiguity"]["dopplerWindow"] >> name;
    if (!Ambiguity::parse_doppler_window(name, dopplerWindow))
    {
      std::cerr << "Error: bad process.ambiguity.dopplerWindow " << name << std::endl;
      return 1;
    }
  }
  const std::string configError = validate_detection_config(detectionConfig);
  if (!configError.empty())
  {
    std::cerr << "Error: process.detection: " << configError << std::endl;
    return 1;
  }

  uint32_t fs;
  double tCpi;
  tree["capture"]["fs"] >> fs;
  tree["process"]["data"]["cpi"] >> tCpi;
  const uint32_t nSamples = fs * tCpi;

  if (fftw_init_threads() == 0)
  {
    std::cerr << "Error in FFTW multithreading." << std::endl;
    return 1;
  }

  int32_t delayMin, delayMax, dopplerMin, dopplerMax;
  tree["process"]["ambiguity"]["delayMin"] >> delayMin;
  tree["process"]["ambiguity"]["delayMax"] >> delayMax;
  tree["process"]["ambiguity"]["dopplerMin"] >> dopplerMin;
  tree["process"]["ambiguity"]["dopplerMax"] >> dopplerMax;
  fftw_plan_with_nthreads(blah2::kBackStageThreads);
  Ambiguity ambiguity(delayMin, delayMax, dopplerMin, dopplerMax, fs, nSamples,
    true, dopplerWindow);

  int32_t delayMinClutter, delayMaxClutter;
  tree["process"]["clutter"]["delayMin"] >> delayMinClutter;
  tree["process"]["clutter"]["delayMax"] >> delayMaxClutter;
  WienerHopf filter(delayMinClutter, delayMaxClutter, nSamples);

  CfarDetector1D cfarDetector1D(detectionConfig.pfa, detectionConfig.nGuard,
    detectionConfig.nTrain, detectionConfig.minDelay, detectionConfig.minDoppler,
    detectionConfig.maxReportedDoppler);
  Interpolate interpolate(true, true);
  const uint16_t nCentroid = static_cast<uint16_t>(detectionConfig.nCentroid);
  Centroid centroid(nCentroid, nCentroid, 1 / tCpi);
  fftw_plan_with_nthreads(blah2::kBackStageThreads);
  SpectrumAnalyser spectrumAnalyser(nSamples, 2000);

  bool isClutter, isDetection;
  tree["process"]["clutter"]["enable"] >> isClutter;
  tree["process"]["detection"]["enable"] >> isDetection;

  IqData x(nSamples), y(nSamples);
  std::vector<int16_t> raw(static_cast<size_t>(nSamples) * 4);
  int failures = 0;
  for (int a = 3; a < argc; a++)
  {
    const std::string path = argv[a];
    const uint64_t timestamp = timestamp_of(path);
    std::ifstream in(path, std::ios::binary);
    in.read(reinterpret_cast<char *>(raw.data()), raw.size() * sizeof(int16_t));
    if (in.gcount() != static_cast<std::streamsize>(raw.size() * sizeof(int16_t)))
    {
      std::cerr << path << ": not a " << nSamples << "-sample frame" << std::endl;
      failures++;
      continue;
    }

    x.clear();
    y.clear();
    for (size_t i = 0; i < raw.size(); i += 4)
    {
      x.push_back({(double)raw[i], (double)raw[i + 1]});
      y.push_back({(double)raw[i + 2], (double)raw[i + 3]});
    }

    if (isClutter && !filter.process(&x, &y))
    {
      // Live blah2 drops this CPI and publishes nothing for it.
      std::cout << timestamp << " filter_failed" << std::endl;
      continue;
    }
    spectrumAnalyser.process(&x);
    Map<std::complex<double>> *map = ambiguity.process(&x, &y);
    map->set_metrics();

    const std::string base = outDir + "/" + std::to_string(timestamp);
    bool ok = write_file(base + ".map.json", map->to_json_km(timestamp, fs));
    size_t nDetections = 0;
    if (isDetection)
    {
      std::unique_ptr<Detection> detection1 = cfarDetector1D.process(map);
      std::unique_ptr<Detection> detection2 = centroid.process(detection1.get());
      std::unique_ptr<Detection> detection = interpolate.process(detection2.get(), map);
      nDetections = detection->get_nDetections();
      ok = write_file(base + ".detection.json", detection->to_json_km(timestamp, fs)) && ok;
    }
    if (!ok)
    {
      std::cerr << base << ": write failed" << std::endl;
      failures++;
    }
    char hash[17];
    std::snprintf(hash, sizeof(hash), "%016llx", (unsigned long long)map_hash(*map));
    std::cout << timestamp << " ok " << nDetections << " " << hash << std::endl;
  }
  return failures == 0 ? 0 : 1;
}
