// The Network capture source against a real IQ stream server on loopback: the
// samples a server streams reach the capture buffers exactly and in order, a
// server running at another sample rate is dropped before any of its samples
// get through, a client whose server restarts reconnects by itself, a server
// that connects to a listening client finds it whenever it starts, and
// BLAH2_CAPTURE_TYPE and BLAH2_CAPTURE_LISTEN override the config only when set.
#include "capture/network/IqDevice.h"
#include "capture/network/IqStreamServer.h"
#include "capture/network/Network.h"
#include "data/IqData.h"

#include <atomic>
#include <chrono>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <ostream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <thread>

using namespace iqstream;
using Complex = std::complex<double>;
using std::chrono::milliseconds;

constexpr uint32_t kFs = 1000000;
constexpr uint32_t kFc = 204640000;
constexpr uint32_t kRampSamples = 3000;

static void require(bool condition, const std::string &message)
{
  if (!condition) throw std::runtime_error(message);
}

// Every wait is a poll with a deadline far above what it needs: the image
// build runs this test under emulation, about ten times slower.
static bool wait_until(const std::function<bool()> &condition)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!condition())
  {
    if (std::chrono::steady_clock::now() > deadline) return false;
    std::this_thread::sleep_for(milliseconds(10));
  }
  return true;
}

static uint32_t length(IqData &buffer)
{
  buffer.lock();
  const uint32_t n = buffer.get_length();
  buffer.unlock();
  return n;
}

// Streams one ramp per open, in three pushes so it spans several frames:
// sample k is A = (k, 1000 + k), B = (-k, -1000 - k).
class RampDevice : public IqDevice
{
public:
  explicit RampDevice(uint32_t rate) : rate(rate) {}
  const char *source() const override { return "synthetic"; }
  uint32_t open(const Hello &hello, std::string &) override
  {
    tuned.store(hello.fc);
    stopping.store(false);
    return 0;
  }
  uint32_t run(IqData *a, IqData *b, std::string &) override
  {
    for (uint32_t k = 0; k < kRampSamples && !stopping.load(); k += 1000)
    {
      a->lock();
      b->lock();
      for (uint32_t i = k; i < k + 1000; i++)
      {
        a->push_back({double(i), double(1000 + i)});
        b->push_back({-double(i), -double(1000 + i)});
      }
      a->unlock();
      b->unlock();
      std::this_thread::sleep_for(milliseconds(20));
    }
    while (!stopping.load()) std::this_thread::sleep_for(milliseconds(5));
    return 0;
  }
  void stop() override { stopping.store(true); }
  bool retune(uint32_t, int, int, int) override { return false; }
  uint32_t fs() const override { return rate; }
  uint32_t fc() const override { return tuned.load(); }
  DeviceStatus status() override { return {}; }

private:
  const uint32_t rate;
  std::atomic<uint32_t> tuned{0};
  std::atomic<bool> stopping{false};
};

// The server's JSON status lines, readable while the server writes them.
class StatusLog : public std::streambuf
{
public:
  // The first line reporting samples sent, or "".
  std::string first_line_with_samples()
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (size_t start = 0, end; (end = text.find('\n', start)) != std::string::npos; start = end + 1)
    {
      const std::string line = text.substr(start, end - start);
      const size_t at = line.find("\"samples\":");
      if (at != std::string::npos && line[at + 10] >= '1' && line[at + 10] <= '9') return line;
    }
    return "";
  }

protected:
  int overflow(int c) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!traits_type::eq_int_type(c, traits_type::eof())) text += static_cast<char>(c);
    return c;
  }
  std::streamsize xsputn(const char *s, std::streamsize n) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    text.append(s, static_cast<size_t>(n));
    return n;
  }

private:
  std::mutex mutex;
  std::string text;
};

// A server on 127.0.0.1, serving until it goes out of scope. With connects, it
// connects to a client listening on the port.
struct Server
{
  RampDevice device;
  StatusLog log;
  std::ostream status{&log};
  IqStreamServer server;
  std::thread thread;
  bool listening = false;

  Server(uint32_t rate, uint16_t port, bool connects = false)
    : device(rate), server(device, "127.0.0.1", port, status)
  {
    // The port of a server that just stopped may take a moment to free.
    listening = wait_until([&] {
      std::string error;
      return connects ? server.connect(error) : server.listen(error);
    });
    if (listening) thread = std::thread([this] { server.run(); });
  }
  ~Server()
  {
    server.request_stop();
    if (thread.joinable()) thread.join();
  }
};

// A Network source capturing from a port, until finish() or the scope ends.
struct Client
{
  IqData a{1 << 16};
  IqData b{1 << 16};
  bool saveIq = false;
  Network network;
  std::thread thread;

  explicit Client(uint16_t port, bool listens = false)
    : network("Network", kFc, kFs, "", &saveIq, "127.0.0.1", port, Hello{}, listens),
      thread([this] { network.process(&a, &b); })
  {
  }
  void finish()
  {
    network.stop();
    if (thread.joinable()) thread.join();
  }
  ~Client() { finish(); }
};

int main()
{
  try
  {
    {
      unsetenv("BLAH2_CAPTURE_TYPE");
      require(resolve_capture_type("RspDuo") == "RspDuo", "unset env did not keep the config type");
      setenv("BLAH2_CAPTURE_TYPE", "Network", 1);
      require(resolve_capture_type("RspDuo") == "Network", "the env did not override the config type");
      setenv("BLAH2_CAPTURE_TYPE", "", 1);
      require(resolve_capture_type("RspDuo") == "RspDuo", "an empty env overrode the config type");
      unsetenv("BLAH2_CAPTURE_TYPE");
      require(!resolve_capture_listen(false) && resolve_capture_listen(true),
        "unset env did not keep the config's listen");
      setenv("BLAH2_CAPTURE_LISTEN", "true", 1);
      require(resolve_capture_listen(false), "BLAH2_CAPTURE_LISTEN=true did not override the config");
      setenv("BLAH2_CAPTURE_LISTEN", "", 1);
      require(!resolve_capture_listen(false), "an empty env overrode the config's listen");
      unsetenv("BLAH2_CAPTURE_LISTEN");
      std::printf("PASS capture type comes from a non-empty BLAH2_CAPTURE_TYPE, else the config\n");
    }

    {
      Server server(kFs, 0);
      require(server.listening, "the server did not listen");
      Client client(server.server.port());
      const bool arrived = wait_until([&] {
        return length(client.a) >= kRampSamples && length(client.b) >= kRampSamples;
      });
      client.finish();
      require(arrived, "the ramp did not arrive");
      require(client.a.get_length() == kRampSamples && client.b.get_length() == kRampSamples,
        "wrong number of samples: " + std::to_string(client.a.get_length()));
      require(client.a[0] == Complex(0, 1000) && client.a[1] == Complex(1, 1001)
        && client.a[2999] == Complex(2999, 3999), "reference channel values");
      require(client.b[0] == Complex(0, -1000) && client.b[1] == Complex(-1, -1001)
        && client.b[2999] == Complex(-2999, -3999), "surveillance channel values");
      for (uint32_t k = 0; k < kRampSamples; k++)
      {
        require(client.a[k] == Complex(k, 1000.0 + k) && client.b[k] == Complex(-double(k), -1000.0 - k),
          "sample " + std::to_string(k) + " out of order");
      }
      require(client.network.gaps() == 0, "gaps counted on a lossless stream");
      require(client.network.samples_received() == kRampSamples, "samples_received");
      std::printf("PASS streamed samples reach both buffers exactly and in order\n");
    }

    {
      Server server(2 * kFs, 0);
      require(server.listening, "the server did not listen");
      Client client(server.server.port());
      const bool sent = wait_until([&] { return !server.log.first_line_with_samples().empty(); });
      const uint32_t pushed = length(client.a) + length(client.b);
      const std::string line = server.log.first_line_with_samples();
      client.finish();
      require(sent, "the server never sent a frame");
      require(pushed == 0 && client.network.samples_received() == 0,
        "samples from a server at the wrong fs reached the buffers");
      require(line.find("\"client\":false") != std::string::npos,
        "the client kept a server at the wrong fs: " + line);
      std::printf("PASS a server at another fs is dropped before any sample gets through\n");
    }

    {
      auto server = std::make_unique<Server>(kFs, 0);
      require(server->listening, "the server did not listen");
      const uint16_t port = server->server.port();
      Client client(port);
      const bool first = wait_until([&] { return client.network.samples_received() >= kRampSamples; });
      server.reset();
      server = std::make_unique<Server>(kFs, port);
      const bool relistened = server->listening;
      const bool resumed = relistened
        && wait_until([&] { return client.network.samples_received() >= 2 * kRampSamples; });
      client.finish();
      require(first, "nothing arrived from the first server");
      require(relistened, "the second server could not listen on the same port");
      require(resumed, "the client did not reconnect to the restarted server");
      std::printf("PASS the client reconnects by itself when its server restarts\n");
    }

    {
      std::string error;
      const net::Handle spare = net::listen_on("127.0.0.1", 0, error);
      const uint16_t port = net::local_port(spare);
      net::close_socket(spare);
      // Nobody listens yet when the server starts connecting.
      Server server(kFs, port, true);
      require(server.listening, "the server did not start connecting");
      for (const char *which : {"first", "restarted"})
      {
        Client client(port, true);
        const bool arrived = wait_until([&] { return client.network.samples_received() >= kRampSamples; });
        client.finish();
        require(arrived, std::string("the server did not find the ") + which + " listening client");
        require(client.a[0] == Complex(0, 1000) && client.a[2999] == Complex(2999, 3999)
          && client.b[2999] == Complex(-2999, -3999) && client.network.gaps() == 0,
          std::string("samples at the ") + which + " listening client");
      }
      std::printf("PASS a server that connects finds its client when it starts and restarts\n");
    }

    std::printf("All Network source checks passed\n");
  }
  catch (const std::exception &error)
  {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
  return 0;
}
