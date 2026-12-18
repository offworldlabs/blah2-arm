// The bridge's stream path without a radio: IqStreamServer serves a device
// that pushes a known ramp on both channels, blah2's Network source reads it
// over loopback TCP, and every sample arrives once, in order, on its own
// channel, with no seq gap, from a device opened with exactly the HELLO. Once
// with the source connecting to the server, once the other way round. And a
// server that connects waits longer each time its device fails at once.
#include "capture/network/IqDevice.h"
#include "capture/network/IqStreamServer.h"
#include "capture/network/Network.h"
#include "data/IqData.h"

#include <atomic>
#include <chrono>
#include <complex>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace iqstream;
using Sample = std::complex<double>;

static void require(bool condition, const std::string &message)
{
  if (!condition) throw std::runtime_error(message);
}

static constexpr uint32_t kSamples = 4096;

// Sample k: channel A (k, -k - 1), channel B (10000 + k, -10001 - k).
class FakeDevice : public IqDevice
{
public:
  /// @param _failing run() fails at once instead of streaming.
  explicit FakeDevice(bool _failing = false) : failing(_failing) {}

  const char *source() const override { return "synthetic"; }

  uint32_t open(const Hello &settings, std::string &) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    hello = settings;
    runningFs = settings.fs;
    runningFc = settings.fc;
    stopped = false;
    opens++;
    return 0;
  }

  uint32_t run(IqData *buffer1, IqData *buffer2, std::string &) override
  {
    if (failing)
      return kErrorDeviceError;
    for (uint32_t k = 0; k < kSamples; k++)
    {
      buffer1->lock();
      buffer2->lock();
      buffer1->push_back(Sample(k, -1.0 - k));
      buffer2->push_back(Sample(10000.0 + k, -10001.0 - k));
      buffer2->unlock();
      buffer1->unlock();
    }
    while (!stopped)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return 0;
  }

  void stop() override { stopped = true; }
  bool retune(uint32_t, int, int, int) override { return false; }
  uint32_t fs() const override { return runningFs; }
  uint32_t fc() const override { return runningFc; }
  DeviceStatus status() override { return {}; }

  std::atomic<int> opens{0};

  Hello seen()
  {
    std::lock_guard<std::mutex> lock(mutex);
    return hello;
  }

private:
  const bool failing;
  std::mutex mutex;
  Hello hello;
  std::atomic<uint32_t> runningFs{0};
  std::atomic<uint32_t> runningFc{0};
  std::atomic<bool> stopped{false};
};

static uint16_t spare_port()
{
  std::string error;
  const net::Handle spare = net::listen_on("127.0.0.1", 0, error);
  const uint16_t port = net::local_port(spare);
  net::close_socket(spare);
  return port;
}

static void stream(bool serverConnects)
{
  FakeDevice device;
  std::ostringstream statusLines;
  std::string error;
  const uint16_t port = serverConnects ? spare_port() : 0;
  IqStreamServer server(device, "127.0.0.1", port, statusLines);
  require(serverConnects ? server.connect(error) : server.listen(error), "start: " + error);
  std::thread serverThread([&server] { server.run(); });

  Hello settings;
  settings.agcSetPoint = -30;
  settings.bandwidthNumber = 50;
  settings.gainReductionA = 40;
  settings.gainReductionB = 52;
  settings.lnaState = 4;
  settings.dabNotch = true;
  settings.rfNotch = false;
  bool saveIq = false;
  Network network("Network", 204640000, 2000000, "", &saveIq, "127.0.0.1",
    serverConnects ? port : server.port(), settings, serverConnects);
  IqData buffer1(2 * kSamples);
  IqData buffer2(2 * kSamples);
  std::thread clientThread([&] { network.process(&buffer1, &buffer2); });

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (network.samples_received() < kSamples && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  network.stop();
  clientThread.join();
  server.request_stop();
  serverThread.join();

  require(network.samples_received() == kSamples,
    "samples received: " + std::to_string(network.samples_received()) + ", expected 4096");
  require(network.gaps() == 0, "seq gaps: " + std::to_string(network.gaps()));

  const Hello seen = device.seen();
  require(seen.fs == 2000000 && seen.fc == 204640000, "HELLO fs/fc");
  require(seen.agcSetPoint == -30 && seen.bandwidthNumber == 50, "HELLO AGC");
  require(seen.gainReductionA == 40 && seen.gainReductionB == 52 && seen.lnaState == 4,
    "HELLO gains");
  require(seen.dabNotch && !seen.rfNotch, "HELLO notches");

  require(buffer1.get_length() == kSamples && buffer2.get_length() == kSamples,
    "buffered samples");
  require(buffer1[0] == Sample(0, -1) && buffer2[0] == Sample(10000, -10001), "first sample");
  require(buffer1[4095] == Sample(4095, -4096) && buffer2[4095] == Sample(14095, -14096),
    "last sample");
  for (uint32_t k = 0; k < kSamples; k++)
  {
    require(buffer1[k] == Sample(k, -1.0 - k), "channel A sample " + std::to_string(k));
    require(buffer2[k] == Sample(10000.0 + k, -10001.0 - k),
      "channel B sample " + std::to_string(k));
  }
}

// The waits after the failures are 1 s, 2 s and 4 s: three opens in 5 s.
static void failing_device()
{
  FakeDevice device(true);
  std::ostringstream statusLines;
  std::string error;
  const uint16_t port = spare_port();
  IqStreamServer server(device, "127.0.0.1", port, statusLines);
  require(server.connect(error), "connect: " + error);
  bool saveIq = false;
  Network network("Network", 204640000, 2000000, "", &saveIq, "127.0.0.1", port, Hello{}, true);
  IqData buffer1(1);
  IqData buffer2(1);
  std::thread clientThread([&] { network.process(&buffer1, &buffer2); });
  std::thread serverThread([&server] { server.run(); });
  std::this_thread::sleep_for(std::chrono::seconds(5));
  network.stop();
  clientThread.join();
  server.request_stop();
  serverThread.join();
  require(device.opens >= 2 && device.opens <= 3,
    "device opens in 5 s: " + std::to_string(device.opens) + ", expected 3");
}

int main()
{
  try
  {
    stream(false);
    stream(true);
    failing_device();
  }
  catch (const std::exception &e)
  {
    std::fprintf(stderr, "testBridgeStream: FAIL: %s\n", e.what());
    return 1;
  }
  std::printf("testBridgeStream: PASS\n");
  return 0;
}
