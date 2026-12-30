// The bridge's stream path without a radio: IqStreamServer serves a device
// that pushes a known ramp on both channels, blah2's Network source reads it
// over loopback TCP, and every sample arrives once, in order, on its own
// channel, with no seq gap, from a device opened with exactly the HELLO. Once
// with the source connecting to the server, once the other way round. And a
// server that connects waits longer each time its device fails at once. Then
// the RSPduo's own device on a faked SDRplay library: the samples the driver
// lost are counted and seq jumps by them, and a retune sent while the radio is
// starting is applied.
#include "RspDuoDevice.h"
#include "SdrplayLibrary.h"
#include "capture/network/IqDevice.h"
#include "capture/network/IqStreamServer.h"
#include "capture/network/Network.h"
#include "data/IqData.h"
#include "data/TuningLog.h"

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

TuningLog g_tuningLog;

// SDRplay's library, faked: one RSPduo, which streams the blocks a test feeds
// it and takes 100 ms for each update.
static sdrplay_api_CallbackFnsT callbacks;
static void *callbackContext;
static std::atomic<bool> initialised{false};
static sdrplay_api_DevParamsT devParams;
static sdrplay_api_RxChannelParamsT channels[2];
static sdrplay_api_DeviceParamsT deviceParameters{&devParams, &channels[0], &channels[1]};
static constexpr uint32_t kBlock = 252;

namespace sdrplay::library
{
Load check(std::string &, std::string &) { return Load::Ok; }
void *open(const std::string &, std::string &) { return &callbacks; }
void close(void *) {}

void *symbol(void *, const char *name)
{
  constexpr auto ok = sdrplay_api_Success;
  const std::string function = std::string(name).substr(std::string("sdrplay_api_").size());
  const auto address = [](auto *f) { return reinterpret_cast<void *>(f); };
  if (function == "ApiVersion")
    return address(+[](float *version) { *version = SDRPLAY_API_VERSION; return ok; });
  if (function == "GetDevices")
    return address(+[](sdrplay_api_DeviceT *found, unsigned int *count, unsigned int)
      { found->hwVer = SDRPLAY_RSPduo_ID; *count = 1; return ok; });
  if (function == "GetDeviceParams")
    return address(+[](HANDLE, sdrplay_api_DeviceParamsT **p) { *p = &deviceParameters; return ok; });
  if (function == "Init")
    return address(+[](HANDLE, sdrplay_api_CallbackFnsT *f, void *context)
      { callbacks = *f; callbackContext = context; initialised = true; return ok; });
  if (function == "Update")
    return address(+[](HANDLE, sdrplay_api_TunerSelectT, sdrplay_api_ReasonForUpdateT,
      sdrplay_api_ReasonForUpdateExtension1T)
      { std::this_thread::sleep_for(std::chrono::milliseconds(100)); return ok; });
  if (function == "Uninit")
    return address(+[](HANDLE) { initialised = false; return ok; });
  if (function == "SelectDevice" || function == "ReleaseDevice")
    return address(+[](sdrplay_api_DeviceT *) { return ok; });
  if (function == "DebugEnable")
    return address(+[](HANDLE, sdrplay_api_DbgLvl_t) { return ok; });
  if (function == "GetErrorString")
    return address(+[](sdrplay_api_ErrT) { return "faked"; });
  return address(+[]() { return ok; });
}
} // namespace sdrplay::library

static void feed(uint32_t firstSampleNum, bool reset = false)
{
  short samples[kBlock] = {};
  sdrplay_api_StreamCbParamsT params{};
  params.firstSampleNum = firstSampleNum;
  callbacks.StreamACbFn(samples, samples, &params, kBlock, reset, callbackContext);
  callbacks.StreamBCbFn(samples, samples, &params, kBlock, reset, callbackContext);
}

template <typename Condition>
static void wait_for(const std::string &what, Condition condition)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!condition())
  {
    require(std::chrono::steady_clock::now() < deadline, "no " + what);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

static Hello radio_settings()
{
  Hello settings;
  settings.fs = 2000000;
  settings.fc = 100000000;
  settings.gainReductionA = settings.gainReductionB = 40;
  settings.lnaState = 4;
  return settings;
}

static void lost_samples()
{
  RspDuoDevice device;
  std::string detail;
  require(device.probe(detail) == 0 && device.open(radio_settings(), detail) == 0, detail);
  IqData buffer1(kBlock);
  IqData buffer2(kBlock);
  std::string failure;
  std::thread runThread([&] { device.run(&buffer1, &buffer2, failure); });
  wait_for("stream", [] { return initialised.load(); });

  uint32_t next = 0xffffff00;
  const auto lost_after = [&](int32_t jump, int blocks, bool reset = false) {
    next += static_cast<uint32_t>(jump);
    for (int i = 0; i < blocks; i++, next += kBlock)
      feed(next, reset);
    return device.status().lost;
  };
  const int32_t ring = 4096 * kBlock;
  const int second = 2000000 / kBlock + 2;
  std::string wrong;
  if (lost_after(0, 3) != 0)
    wrong = "a loss where the 32-bit number wraps";
  else if (lost_after(1000, 1) != 1000)
    wrong = "1000 lost samples not counted";
  else if (lost_after(-300, 1) != 1000 || lost_after(300, 1) != 1000)
    wrong = "a jump back and forward counted";
  else if (lost_after(ring + 500, 9) != 1000 || lost_after(-ring - 500, second) != 1000)
    wrong = "a leap that was taken back counted";
  else if (lost_after(ring + 500, second) != 1500u + ring)
    wrong = "a leap that stayed not counted";
  else if (lost_after(7000, 1, true) != 1500u + ring)
    wrong = "a reset counted";
  device.stop();
  runThread.join();
  require(wrong.empty(), wrong);
}

// A bridge on the faked library, serving until it goes out of scope.
struct Bridge
{
  RspDuoDevice device;
  std::ostringstream statusLines;
  IqStreamServer server{device, "127.0.0.1", 0, statusLines};
  std::thread thread;

  Bridge()
  {
    std::string error;
    require(server.listen(error), error);
    thread = std::thread([this] { server.run(); });
  }
  void stop()
  {
    server.request_stop();
    if (thread.joinable())
      thread.join();
  }
  ~Bridge() { stop(); }
};

// Reads the frames itself, to see seq.
static void seq_jumps_by_the_loss()
{
  Bridge bridge;
  std::string error;
  const net::Handle client = net::begin_connect("127.0.0.1", bridge.server.port(), error);
  std::vector<uint8_t> hello;
  encode_hello(hello, radio_settings());
  wait_for("connection", [&] { return net::send_some(client, hello.data(), hello.size()) > 0; });
  wait_for("stream", [] { return initialised.load(); });
  Decoder decoder;
  Message frame;
  const auto next_seq = [&] {
    wait_for("frame", [&] {
      uint8_t bytes[4096];
      const ptrdiff_t n = net::recv_some(client, bytes, sizeof(bytes));
      if (n > 0)
        decoder.feed(bytes, static_cast<size_t>(n));
      return decoder.next(frame) == Decoder::Status::Message;
    });
    return frame.data.seq;
  };
  feed(0);
  const uint64_t first = next_seq();
  feed(kBlock + 5000);
  const uint64_t second = next_seq();
  net::close_socket(client);
  bridge.stop();
  require(first == 0 && second == kBlock + 5000, "seq after 5000 lost samples: " + std::to_string(second));
  require(bridge.statusLines.str().find("\"gaps\":1,\"lost\":5000}") != std::string::npos,
    "status lines: " + bridge.statusLines.str());
}

static void retune_during_start_up()
{
  Bridge bridge;
  bool saveIq = false;
  Network network("Network", 100000000, 2000000, "", &saveIq, "127.0.0.1", bridge.server.port(),
    radio_settings());
  IqData buffer1(kBlock);
  IqData buffer2(kBlock);
  std::thread clientThread([&] { network.process(&buffer1, &buffer2); });
  wait_for("stream", [] { return initialised.load(); });
  std::atomic<bool> feeding{true};
  std::thread radioThread([&] {
    for (uint32_t next = 0; feeding; next += kBlock, std::this_thread::sleep_for(std::chrono::milliseconds(1)))
      feed(next);
  });
  wait_for("samples", [&] { return network.samples_received() > 0; });
  const bool starting = !bridge.device.ready();
  bool fcChanged = false;
  const bool retuned = network.retune(101600000, 40, 50, 4, fcChanged);
  feeding = false;
  radioThread.join();
  network.stop();
  clientThread.join();
  require(starting, "the radio was ready before the retune was sent");
  require(retuned && fcChanged && channels[0].tunerParams.rfFreq.rfHz == 101600000,
    "the retune was not applied");
}

int main()
{
  try
  {
    stream(false);
    stream(true);
    failing_device();
    lost_samples();
    seq_jumps_by_the_loss();
    retune_during_start_up();
  }
  catch (const std::exception &e)
  {
    std::fprintf(stderr, "testBridgeStream: FAIL: %s\n", e.what());
    return 1;
  }
  std::printf("testBridgeStream: PASS\n");
  return 0;
}
