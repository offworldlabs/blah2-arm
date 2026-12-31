#include "IqStreamServer.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <exception>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace iqstream
{

namespace
{

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr seconds kHelloTimeout{5};
constexpr seconds kStatusInterval{5};
constexpr seconds kLingerTimeout{2};
constexpr milliseconds kPumpInterval{5};
// DATA's peak levels are the highest reading over this span: blah2 reads a
// local RSPduo's peak once a second, and the RSPduo holds it between reads.
constexpr seconds kPeakWindow{1};
// Connecting to the client: how long an attempt may take, the wait after one
// that failed or a stream that ended, and the most it grows to while the
// device cannot be opened.
constexpr seconds kDialTimeout{3};
constexpr seconds kFirstRedial{1};
constexpr seconds kMaxRedial{5};
// A stream whose device failed sooner than this counts as one that could not
// be opened.
constexpr seconds kShortStream{5};
constexpr seconds kUnreachableLogInterval{60};
// The status names an address that has not answered for this long; a client
// that is still starting is no news.
constexpr seconds kUnreachableNotice{30};
constexpr seconds kLostLogInterval{60};
// How long a TUNE may wait for a device that is still starting. blah2 gives up
// on one after 8 s and sends it again, but takes it up if it is applied later.
constexpr seconds kTuneWait{10};
constexpr int kPollTimeoutMs = 100;
constexpr int kErrorSendTimeoutMs = 500;
constexpr size_t kMaxLingering = 8;
constexpr size_t kReadChunk = 64 * 1024;
// Capture buffers and the send queue each hold one second at fs, within these
// bounds: at least one full frame, and at most 2^23 samples (128 MiB a buffer).
constexpr uint32_t kMinBufferSamples = kMaxSamplesPerFrame;
constexpr uint32_t kMaxBufferSamples = 1u << 23;

static_assert(std::atomic<bool>::is_always_lock_free,
  "request_stop() runs in a signal handler");

void log_line(const std::string &line)
{
  std::cerr << "iq-stream: " << line << std::endl;
}

/// @brief Same rule as the IQ cache: exact for int16 values, otherwise
/// rounded half away from zero and clipped; NaN gives -32768.
inline int16_t to_int16(double v)
{
  if (v >= -32768.0 && v <= 32767.0)
    return static_cast<int16_t>(v < 0 ? v - 0.5 : v + 0.5);
  return v > 0 ? 32767 : -32768;
}

/// @brief Send all of data on a non-blocking socket, waiting at most
/// timeoutMs in total. For the last bytes before a close.
bool send_bounded(net::Handle fd, const uint8_t *data, size_t length, int timeoutMs)
{
  const Clock::time_point deadline = Clock::now() + milliseconds(timeoutMs);
  while (length > 0)
  {
    const ptrdiff_t n = net::send_some(fd, data, length);
    if (n > 0)
    {
      data += n;
      length -= static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && net::interrupted(net::last_error()))
      continue;
    if (n < 0 && net::would_block(net::last_error()))
    {
      const auto left = std::chrono::duration_cast<milliseconds>(deadline - Clock::now());
      if (left.count() <= 0)
        return false;
      pollfd p{fd, POLLOUT, 0};
      net::poll(&p, 1, static_cast<int>(left.count()));
      continue;
    }
    return false;
  }
  return true;
}

std::string json_escape(const std::string &s)
{
  std::string out;
  out.reserve(s.size() + 2);
  for (const char c : s)
  {
    switch (c)
    {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20)
        {
          char escaped[8];
          std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(c));
          out += escaped;
        }
        else
          out += c;
    }
  }
  return out;
}

std::atomic<IqStreamServer *> g_stopTarget{nullptr};
static_assert(std::atomic<IqStreamServer *>::is_always_lock_free,
  "read in a signal handler");

/// @brief Set when run() returns: the device is released and "stopped" printed.
std::atomic<bool> g_runReturned{false};

/// @brief Held by the threads that stop the server (the stdin reader, the
/// Windows console handler) while they use g_stopTarget, and by the
/// destructor while it clears it. Never destroyed, as those threads may
/// outlive main().
std::mutex &stop_target_mutex()
{
  static std::mutex *mutex = new std::mutex;
  return *mutex;
}

/// @brief request_stop() from a thread, never on a destroyed server.
void stop_from_thread()
{
  std::lock_guard<std::mutex> lock(stop_target_mutex());
  IqStreamServer *server = g_stopTarget.load();
  if (server != nullptr)
    server->request_stop();
}

#ifdef _WIN32
/// @brief Console control events, each on a thread of its own. Windows ends
/// the process once the handler returns from a close, logoff or shutdown
/// event, so for those it first waits up to 4 s for run() to return.
BOOL WINAPI on_console_event(DWORD event)
{
  switch (event)
  {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
      stop_from_thread();
      return TRUE;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
      stop_from_thread();
      for (int waited = 0; waited < 4000 && !g_runReturned.load(); waited += 10)
        ::Sleep(10);
      return TRUE;
    default:
      return FALSE;
  }
}
#else
void on_stop_signal(int)
{
  const int saved = errno;
  IqStreamServer *server = g_stopTarget.load();
  if (server != nullptr)
    server->request_stop();
  errno = saved;
}
#endif

} // namespace

IqStreamServer::IqStreamServer(IqDevice &_device, std::string _host,
  uint16_t _port, std::ostream &_statusOut)
  : device(_device), host(std::move(_host)), addressPort(_port),
    statusOut(_statusOut), readBuffer(kReadChunk)
{
  net::open_wake(wakePipe);
}

IqStreamServer::~IqStreamServer()
{
  {
    std::lock_guard<std::mutex> lock(stop_target_mutex());
    IqStreamServer *self = this;
    g_stopTarget.compare_exchange_strong(self, nullptr);
  }
  end_session("server destroyed");
  for (const Lingering &l : lingering)
    net::close_socket(l.fd);
  for (const net::Handle fd : {listenFd, dialFd})
    if (fd != net::kInvalid)
      net::close_socket(fd);
  for (const net::Handle fd : wakePipe)
    if (fd != net::kInvalid)
      net::close_socket(fd);
}

bool IqStreamServer::listen(std::string &error)
{
  if (wakePipe[0] == net::kInvalid)
  {
    error = "cannot create the wake pipe";
    return false;
  }
  if (listenFd != net::kInvalid || dialing)
  {
    error = "already started";
    return false;
  }
  if (host.empty())
  {
    error = "listen host is empty";
    return false;
  }
  listenFd = net::listen_on(host, addressPort, error);
  if (listenFd == net::kInvalid)
    return false;
  boundPort = net::local_port(listenFd);
  return true;
}

bool IqStreamServer::connect(std::string &error)
{
  if (wakePipe[0] == net::kInvalid)
  {
    error = "cannot create the wake pipe";
    return false;
  }
  if (listenFd != net::kInvalid || dialing)
  {
    error = "already started";
    return false;
  }
  if (addressPort == 0)
  {
    error = "cannot connect to port 0";
    return false;
  }
  if (!net::numeric_address(host, error))
    return false;
  dialing = true;
  return true;
}

void IqStreamServer::request_stop()
{
  stopRequested.store(true);
  wake();
}

void IqStreamServer::wake()
{
  if (wakePipe[1] != net::kInvalid)
    net::wake(wakePipe[1]);
}

void IqStreamServer::run()
{
  struct Returned
  {
    ~Returned() { g_runReturned.store(true); }
  } returned;
  if (listenFd == net::kInvalid && !dialing)
  {
    log_line("run() needs a successful listen() or connect() first");
    return;
  }
  std::string why;
  uint32_t code = 0;
  try
  {
    code = device.probe(why);
  }
  catch (const std::exception &e)
  {
    code = kErrorDeviceError;
    why = e.what();
  }
  if (code == 0)
    state = "waiting";
  else
    enter_error_state(code, why);
  publish(false);

  std::vector<pollfd> fds;
  while (!stopRequested.load())
  {
    // Fixed slots first, then the lingering sockets as they are now; any
    // socket added while handling this round is polled from the next one.
    fds.clear();
    fds.push_back({wakePipe[0], POLLIN, 0});
    if (dialing)
      fds.push_back({dialFd, POLLOUT, 0});
    else
      fds.push_back({listenFd, POLLIN, 0});
    fds.push_back({clientFd, POLLIN, 0});
    for (const Lingering &l : lingering)
      fds.push_back({l.fd, POLLIN, 0});
    if (clientFd != net::kInvalid && streaming)
    {
      std::lock_guard<std::mutex> lock(queueMutex);
      if (inflightSent < inflight.size() || !queue.empty())
        fds[2].events |= POLLOUT;
    }
    const int ready = net::poll(fds.data(), fds.size(), kPollTimeoutMs);
    if (ready < 0 && !net::interrupted(net::last_error()))
    {
      log_line(std::string("poll failed: ") + net::error_text(net::last_error()));
      break;
    }
    if (stopRequested.load())
      break;
    if (ready > 0 && (fds[0].revents & POLLIN))
    {
      char sink[256];
      while (net::wake_read(wakePipe[0], sink, sizeof(sink)) > 0)
      {
      }
    }

    // Lingering first: its poll slots match the list only until it changes.
    if (ready > 0)
      service_lingering(fds.data() + 3, fds.size() - 3);
    if (streaming && deviceDone.load())
      end_session("the device stopped streaming");
    if (ready > 0 && clientFd != net::kInvalid && (fds[2].revents & (POLLIN | POLLHUP | POLLERR)))
      read_client();
    if (clientFd != net::kInvalid && streaming)
      write_client();
    if (dialing)
      dial(ready > 0 ? fds[1].revents : 0);
    else if (ready > 0 && (fds[1].revents & POLLIN))
      accept_clients();

    const Clock::time_point now = Clock::now();
    if (clientFd != net::kInvalid && !streaming && now - acceptedAt > kHelloTimeout)
      end_session("no HELLO within 5 s");
    for (size_t i = 0; i < lingering.size();)
    {
      if (now >= lingering[i].deadline)
      {
        net::close_socket(lingering[i].fd);
        lingering.erase(lingering.begin() + i);
      }
      else
        i++;
    }
    const uint64_t overrunCount = overruns.load();
    if (overrunCount != overrunsLogged)
    {
      log_line("capture buffer overran " + std::to_string(overrunCount - overrunsLogged)
        + " time(s): samples were lost before framing");
      overrunsLogged = overrunCount;
    }
    log_lost();
    publish(streaming && now >= nextStatus);
  }

  end_session("stop requested");
  for (const Lingering &l : lingering)
    net::close_socket(l.fd);
  lingering.clear();
  state = "stopped";
  detail.clear();
  publish(false);
  for (net::Handle *fd : {&listenFd, &dialFd})
  {
    if (*fd != net::kInvalid)
      net::close_socket(*fd);
    *fd = net::kInvalid;
  }
  dialing = false;
}

void IqStreamServer::dial(int revents)
{
  if (clientFd != net::kInvalid)
    return;
  const Clock::time_point now = Clock::now();
  std::string error;
  if (dialFd == net::kInvalid)
  {
    if (now < nextDial)
      return;
    dialFd = net::begin_connect(host, addressPort, error);
    dialStarted = now;
    if (dialFd == net::kInvalid)
      note_unreachable(error);
    return;
  }
  int result = 0;
  if (revents & (POLLOUT | POLLERR | POLLHUP))
    result = net::connect_result(dialFd);
  else if (now - dialStarted > kDialTimeout)
    result = net::timed_out_error();
  else
    return;
  if (result != 0)
  {
    error = net::error_text(result);
    net::close_socket(dialFd);
    dialFd = net::kInvalid;
    note_unreachable(error);
    return;
  }
  clientFd = dialFd;
  dialFd = net::kInvalid;
  acceptedAt = now;
  decoder.reset();
}

void IqStreamServer::note_unreachable(const std::string &why)
{
  const Clock::time_point now = Clock::now();
  const std::string text = "no client at " + host + ":" + std::to_string(addressPort) + ": " + why;
  nextDial = now + kFirstRedial;
  if (!unreachable)
    unreachableSince = now;
  else if (state == "waiting" && now - unreachableSince >= kUnreachableNotice)
    detail = text;
  if (unreachable && now - unreachableLogged < kUnreachableLogInterval)
    return;
  log_line(text + (unreachable ? "; still trying" : "; trying every second"));
  unreachable = true;
  unreachableLogged = now;
}

void IqStreamServer::redial_after_failure()
{
  nextDial = Clock::now() + redialDelay;
  redialDelay = std::min(redialDelay * 2, kMaxRedial);
}

void IqStreamServer::accept_clients()
{
  for (;;)
  {
    const net::Handle fd = ::accept(listenFd, nullptr, nullptr);
    if (fd == net::kInvalid)
    {
      const int error = net::last_error();
      if (net::interrupted(error))
        continue;
      if (!net::would_block(error) && !net::accept_aborted(error))
        log_line(std::string("accept failed: ") + net::error_text(error));
      return;
    }
    net::set_socket_flags(fd);
    if (clientFd != net::kInvalid)
    {
      reject_busy(fd);
      continue;
    }
    clientFd = fd;
    acceptedAt = Clock::now();
    decoder.reset();
    log_line("client connected");
  }
}

void IqStreamServer::reject_busy(net::Handle fd)
{
  log_line("second client refused: busy");
  std::vector<uint8_t> bytes;
  encode_error(bytes, {kErrorBusy, "another client is connected"});
  send_bounded(fd, bytes.data(), bytes.size(), 0);
  linger(fd);
}

void IqStreamServer::linger(net::Handle fd)
{
  // Closing with the peer's unread bytes (its HELLO) in our receive buffer
  // would reset the connection and could discard the ERROR before the peer
  // reads it. So: no more sends, drain what arrives, close on EOF or timeout.
  net::shutdown_send(fd);
  if (lingering.size() >= kMaxLingering)
  {
    net::close_socket(lingering.front().fd);
    lingering.erase(lingering.begin());
  }
  lingering.push_back({fd, Clock::now() + kLingerTimeout});
}

void IqStreamServer::service_lingering(const pollfd *fds, size_t count)
{
  // fds[i] polled lingering[i]; entries are only appended after the poll, and
  // erasing walks backwards so the indices stay aligned.
  for (size_t i = count; i-- > 0;)
  {
    if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
      continue;
    ptrdiff_t n;
    while ((n = net::recv_some(lingering[i].fd, readBuffer.data(), readBuffer.size())) > 0)
    {
    }
    if (n == 0 || (!net::would_block(net::last_error()) && !net::interrupted(net::last_error())))
    {
      net::close_socket(lingering[i].fd);
      lingering.erase(lingering.begin() + i);
    }
  }
}

void IqStreamServer::read_client()
{
  for (;;)
  {
    const ptrdiff_t n = net::recv_some(clientFd, readBuffer.data(), readBuffer.size());
    if (n == 0)
    {
      end_session("client disconnected");
      return;
    }
    if (n < 0)
    {
      const int error = net::last_error();
      if (net::interrupted(error))
        continue;
      if (!net::would_block(error))
        end_session(std::string("receive failed: ") + net::error_text(error));
      return;
    }
    decoder.feed(readBuffer.data(), static_cast<size_t>(n));
    for (;;)
    {
      const Decoder::Status status = decoder.next(message);
      if (status == Decoder::Status::NeedMore)
        break;
      if (status == Decoder::Status::Invalid)
      {
        end_session("protocol error: " + decoder.error());
        return;
      }
      handle(message);
      if (clientFd == net::kInvalid)
        return;
    }
  }
}

void IqStreamServer::handle(const Message &m)
{
  switch (m.type)
  {
    case MessageType::Hello:
      if (streaming)
        end_session("second HELLO");
      else
        open_device(m.hello);
      return;
    case MessageType::Tune:
      if (!streaming)
      {
        end_session("TUNE before HELLO");
        return;
      }
      {
        std::lock_guard<std::mutex> lock(tuneMutex);
        waitingTune = m.tune;
        tuneReceived = Clock::now();
        tuneWaiting = true;
      }
      tuneSignal.notify_one();
      return;
    case MessageType::Data:
    case MessageType::Error:
      end_session(std::string("client sent ") + (m.type == MessageType::Data ? "DATA" : "ERROR"));
      return;
  }
}

void IqStreamServer::tune_device()
{
  std::unique_lock<std::mutex> lock(tuneMutex);
  while (!tuneStop)
  {
    if (!tuneWaiting)
    {
      tuneSignal.wait(lock);
      continue;
    }
    const bool ready = device.ready();
    if (!ready && Clock::now() - tuneReceived < kTuneWait)
    {
      tuneSignal.wait_for(lock, kPumpInterval);
      continue;
    }
    const Tune tune = waitingTune;
    tuneWaiting = false;
    lock.unlock();
    const bool applied = ready && device.retune(tune.fc, tune.gainReductionA,
      tune.gainReductionB, tune.lnaState);
    // A retune that failed part way may have moved the frequency: the frames
    // say so, under the old generation.
    const uint64_t generation = applied ? tune.generation : tuning.load() >> 32;
    tuning.store((generation << 32) | device.fc());
    lock.lock();
    if (!applied && !tuneStop)
      log_line("retune to " + std::to_string(tune.fc)
        + (ready ? " Hz refused by the device" : " Hz dropped: the device is still starting"));
  }
}

void IqStreamServer::open_device(const Hello &hello)
{
  unreachable = false;
  std::string why;
  uint32_t code = 0;
  try
  {
    code = device.probe(why);
    if (code == 0)
      code = device.open(hello, why);
  }
  catch (const std::exception &e)
  {
    code = kErrorDeviceError;
    why = e.what();
  }
  if (code != 0)
  {
    log_line(std::string("open failed: ") + error_name(code) + ": " + why);
    std::vector<uint8_t> bytes;
    encode_error(bytes, {code, why});
    send_bounded(clientFd, bytes.data(), bytes.size(), kErrorSendTimeoutMs);
    close_client(true);
    redial_after_failure();
    enter_error_state(code, why);
    return;
  }
  streamingSince = Clock::now();

  const uint32_t samples = std::clamp(device.fs(), kMinBufferSamples, kMaxBufferSamples);
  buffer1 = std::make_unique<IqData>(samples);
  buffer2 = std::make_unique<IqData>(samples);
  queueLimit = samples;
  nextSeq = 0;
  deviceLost = 0;
  jumping = false;
  peakWindow.clear();
  tuning.store(device.fc());
  deviceDone.store(false);
  pumpStop.store(false);
  tuneStop = false;
  tuneWaiting = false;
  runResult = 0;
  runDetail.clear();
  streaming = true;
  deviceThread = std::thread([this]() {
    try
    {
      runResult = device.run(buffer1.get(), buffer2.get(), runDetail);
    }
    catch (const std::exception &e)
    {
      runResult = kErrorDeviceError;
      runDetail = e.what();
    }
    deviceDone.store(true);
    wake();
  });
  pumpThread = std::thread(&IqStreamServer::pump, this);
  tuneThread = std::thread(&IqStreamServer::tune_device, this);
  state = "streaming";
  detail.clear();
  log_line("streaming at " + std::to_string(device.fs()) + " Hz, fc "
    + std::to_string(device.fc()) + " Hz");
}

void IqStreamServer::write_client()
{
  for (;;)
  {
    if (inflightSent == inflight.size())
    {
      std::lock_guard<std::mutex> lock(queueMutex);
      if (queue.empty())
        return;
      inflight = std::move(queue.front().bytes);
      inflightSamples = queue.front().nSamples;
      inflightSent = 0;
      queuedSamples -= inflightSamples;
      queue.pop_front();
    }
    const ptrdiff_t n = net::send_some(clientFd, inflight.data() + inflightSent,
      inflight.size() - inflightSent);
    if (n < 0)
    {
      const int error = net::last_error();
      if (net::interrupted(error))
        continue;
      if (!net::would_block(error))
        end_session(std::string("send failed: ") + net::error_text(error));
      return;
    }
    inflightSent += static_cast<size_t>(n);
    if (inflightSent == inflight.size())
    {
      samplesSent += inflightSamples;
      inflightSamples = 0;
    }
  }
}

void IqStreamServer::end_session(const std::string &why)
{
  if (clientFd == net::kInvalid && !streaming)
    return;
  if (dialing && !streaming)
  {
    // No HELLO came: whatever took the connection is not a client yet, such
    // as a container port forwarder whose container has not started.
    close_client(false);
    if (!stopRequested.load())
      note_unreachable(why);
    return;
  }
  log_line("session ended: " + why);
  uint32_t code = 0;
  std::string reason;
  if (streaming)
  {
    {
      std::lock_guard<std::mutex> lock(tuneMutex);
      tuneStop = true;
    }
    tuneSignal.notify_one();
    // Before the device, which can take seconds to stop: samples nobody is
    // left to read are not lost.
    pumpStop.store(true);
    if (pumpThread.joinable())
      pumpThread.join();
    device.stop();
    if (tuneThread.joinable())
      tuneThread.join();
    if (deviceThread.joinable())
      deviceThread.join();
    streaming = false;
    code = runResult;
    reason = runDetail;
    {
      std::lock_guard<std::mutex> lock(queueMutex);
      queue.clear();
      queuedSamples = 0;
    }
    buffer1.reset();
    buffer2.reset();
  }
  if (clientFd != net::kInvalid)
  {
    if (code != 0)
    {
      // Finish the frame in flight so the ERROR lands on a message boundary.
      std::vector<uint8_t> tail(inflight.begin() + inflightSent, inflight.end());
      encode_error(tail, {code, reason});
      send_bounded(clientFd, tail.data(), tail.size(), kErrorSendTimeoutMs);
    }
    close_client(code != 0);
  }
  if (code != 0 && Clock::now() - streamingSince < kShortStream)
    redial_after_failure();
  else
  {
    redialDelay = kFirstRedial;
    nextDial = Clock::now() + kFirstRedial;
  }
  if (code != 0)
    enter_error_state(code, reason);
  else
  {
    state = "waiting";
    detail.clear();
  }
}

void IqStreamServer::close_client(bool afterError)
{
  if (afterError)
    linger(clientFd);
  else
    net::close_socket(clientFd);
  clientFd = net::kInvalid;
  decoder.reset();
  inflight.clear();
  inflightSent = 0;
  inflightSamples = 0;
}

void IqStreamServer::pump()
{
  while (!pumpStop.load())
  {
    std::this_thread::sleep_for(kPumpInterval);
    drain();
  }
}

void IqStreamServer::drain()
{
  // status() hands each peak over once, so every tick's reading joins the
  // window, whether or not the tick finds samples to frame. The reading just
  // added is never expired, so the window always holds at least that one.
  const DeviceStatus status = device.status();
  const Clock::time_point now = Clock::now();
  peakWindow.push_back({now, peak_to_centi_db(status.peakDbfsA),
    peak_to_centi_db(status.peakDbfsB)});
  while (now - peakWindow.front().at >= kPeakWindow)
    peakWindow.pop_front();
  DataInfo info;
  const uint64_t tuned = tuning.load();
  info.fs = device.fs();
  info.fc = static_cast<uint32_t>(tuned);
  info.tuneGeneration = static_cast<uint32_t>(tuned >> 32);
  info.flags = (status.overloadA ? kFlagOverloadA : 0) | (status.overloadB ? kFlagOverloadB : 0);
  info.overloadCountA = status.overloadCountA;
  info.overloadCountB = status.overloadCountB;
  info.peakCentiDbA = kPeakFloorCentiDb;
  info.peakCentiDbB = kPeakFloorCentiDb;
  for (const PeakReading &reading : peakWindow)
  {
    info.peakCentiDbA = std::max(info.peakCentiDbA, reading.centiDbA);
    info.peakCentiDbB = std::max(info.peakCentiDbB, reading.centiDbB);
  }

  // Same lock order as the device: buffer1, then buffer2.
  uint32_t available;
  buffer1->lock();
  buffer2->lock();
  available = std::min(buffer1->get_length(), buffer2->get_length());
  // A full buffer means the device has been overwriting its oldest samples:
  // a loss seq cannot show, so it is logged and counted as a gap.
  if (buffer1->get_length() == buffer1->get_n() || buffer2->get_length() == buffer2->get_n())
  {
    overruns.fetch_add(1);
    gaps.fetch_add(1);
  }
  scratch.resize(4 * static_cast<size_t>(available));
  for (uint32_t i = 0; i < available; i++)
  {
    const std::complex<double> a = buffer1->pop_front();
    const std::complex<double> b = buffer2->pop_front();
    scratch[4 * i] = to_int16(a.real());
    scratch[4 * i + 1] = to_int16(a.imag());
    scratch[4 * i + 2] = to_int16(b.real());
    scratch[4 * i + 3] = to_int16(b.imag());
  }
  buffer2->unlock();
  buffer1->unlock();
  if (available == 0)
    return;

  // seq counts every sample the device produced, so what it lost and what a
  // dropped frame held are exactly the jump the client sees.
  if (status.lost > deviceLost)
  {
    count_lost(lostInDevice, status.lost - deviceLost);
    nextSeq += status.lost - deviceLost;
    deviceLost = status.lost;
  }
  std::vector<Frame> frames;
  for (uint32_t done = 0; done < available;)
  {
    info.nSamples = std::min(available - done, kMaxSamplesPerFrame);
    info.seq = nextSeq;
    Frame frame{{}, info.nSamples};
    encode_data(frame.bytes, info, scratch.data() + 4 * static_cast<size_t>(done));
    frames.push_back(std::move(frame));
    nextSeq += info.nSamples;
    done += info.nSamples;
  }
  {
    std::lock_guard<std::mutex> lock(queueMutex);
    for (Frame &frame : frames)
    {
      if (queuedSamples + frame.nSamples > queueLimit)
      {
        count_lost(lostInQueue, frame.nSamples);
        continue;
      }
      jumping = false;
      queuedSamples += frame.nSamples;
      queue.push_back(std::move(frame));
    }
  }
  wake();
}

void IqStreamServer::count_lost(std::atomic<uint64_t> &counter, uint64_t samples)
{
  // One gap per jump of seq, however many losses it covers.
  if (!jumping)
    gaps.fetch_add(1);
  jumping = true;
  counter.fetch_add(samples);
}

void IqStreamServer::log_lost()
{
  const uint64_t inDevice = lostInDevice.load();
  const uint64_t inQueue = lostInQueue.load();
  const Clock::time_point now = Clock::now();
  if (inDevice + inQueue == lostLogged || now < nextLostLog)
    return;
  log_line("samples lost per channel since the start: " + std::to_string(inDevice)
    + " in the device, " + std::to_string(inQueue) + " dropped for a slow client; gaps: "
    + std::to_string(gaps.load()));
  lostLogged = inDevice + inQueue;
  nextLostLog = now + kLostLogInterval;
}

void IqStreamServer::enter_error_state(uint32_t code, const std::string &why)
{
  state = error_state(code);
  // busy, bad-settings and unknown codes are not states: the server stays
  // waiting and the detail names the code.
  detail = state == "waiting" ? std::string(error_name(code)) + ": " + why : why;
}

void IqStreamServer::publish(bool periodic)
{
  // A connection this end made counts once the client has sent its HELLO.
  const bool client = dialing ? streaming : clientFd != net::kInvalid;
  const uint32_t fs = streaming ? device.fs() : 0;
  const uint32_t fc = streaming ? device.fc() : 0;
  if (!periodic && printedOnce && state == lastState && detail == lastDetail
      && client == lastClient && fs == lastFs && fc == lastFc)
    return;
  statusOut << "{\"state\":\"" << json_escape(state) << "\",\"detail\":\""
    << json_escape(detail) << "\",\"source\":\"" << json_escape(device.source())
    << "\",\"fs\":" << fs << ",\"fc\":" << fc << ",\"client\":"
    << (client ? "true" : "false") << ",\"samples\":" << samplesSent
    << ",\"gaps\":" << gaps.load()
    << ",\"lost\":" << lostInDevice.load() + lostInQueue.load() << "}\n" << std::flush;
  printedOnce = true;
  lastState = state;
  lastDetail = detail;
  lastClient = client;
  lastFs = fs;
  lastFc = fc;
  nextStatus = Clock::now() + kStatusInterval;
}

void install_stop_signals(IqStreamServer &server)
{
  g_stopTarget.store(&server);
#ifdef _WIN32
  ::SetConsoleCtrlHandler(on_console_event, TRUE);
#else
  struct sigaction stop{};
  stop.sa_handler = on_stop_signal;
  sigemptyset(&stop.sa_mask);
  stop.sa_flags = SA_RESTART;
  sigaction(SIGTERM, &stop, nullptr);
  sigaction(SIGINT, &stop, nullptr);
  struct sigaction ignore{};
  ignore.sa_handler = SIG_IGN;
  sigemptyset(&ignore.sa_mask);
  sigaction(SIGPIPE, &ignore, nullptr);
#endif
}

void stop_on_stdin_eof(IqStreamServer &server)
{
  g_stopTarget.store(&server);
  // No iostreams here: the thread may still be reading when main() returns.
  std::thread([] {
    char buffer[256];
#ifdef _WIN32
    const HANDLE in = ::GetStdHandle(STD_INPUT_HANDLE);
    DWORD n = 0;
    if (in != nullptr && in != INVALID_HANDLE_VALUE)
    {
      while (::ReadFile(in, buffer, sizeof(buffer), &n, nullptr) && n > 0)
      {
      }
    }
#else
    for (;;)
    {
      const ssize_t n = ::read(STDIN_FILENO, buffer, sizeof(buffer));
      if (n > 0 || (n < 0 && errno == EINTR))
        continue;
      break;
    }
#endif
    stop_from_thread();
  }).detach();
}

} // namespace iqstream
