#include "Network.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <iterator>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace
{

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr milliseconds kFirstRetry{1000};
constexpr milliseconds kMaxRetry{5000};
constexpr seconds kLogInterval{60};
constexpr seconds kTuneTimeout{2};
// Frames come at least every 10 ms while a server streams, and opening the
// device takes a few seconds at most, so a silent connection is a dead one.
constexpr seconds kIdleTimeout{10};
constexpr int kConnectTimeoutMs = 3000;
constexpr int kPollTimeoutMs = 200;
constexpr size_t kReadChunk = 64 * 1024;
// Reads per wakeup before stop() and queued TUNEs get a look in.
constexpr int kReadsPerPoll = 16;
// TUNEs the device refused are never seen applied; keep the newest only.
constexpr size_t kMaxPendingTunes = 64;
constexpr const char *kDefaultHost = "127.0.0.1";
constexpr uint16_t kDefaultPort = 30120;

// A server that has gone away must never raise SIGPIPE: MSG_NOSIGNAL per send
// where it exists (Linux), SO_NOSIGPIPE per socket on macOS.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

void set_flags(int fd)
{
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
}

void set_socket_flags(int fd)
{
  set_flags(fd);
#ifdef SO_NOSIGPIPE
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

void drain_pipe(int fd)
{
  char sink[64];
  while (::read(fd, sink, sizeof(sink)) > 0)
  {
  }
}

void log_error(const std::string &line)
{
  std::cerr << "[Network] " << line << std::endl;
}

void log_info(const std::string &line)
{
  std::cout << "[Network] " << line << std::endl;
}

/// @brief The variable's value, or nullptr when it is unset or empty.
const char *env_value(const char *name)
{
  const char *value = std::getenv(name);
  return value != nullptr && value[0] != '\0' ? value : nullptr;
}

/// @brief Decimal digits only, 1 to 65535.
bool parse_port(const std::string &text, uint16_t &port)
{
  if (text.empty() || text.size() > 5)
    return false;
  unsigned long value = 0;
  for (const char c : text)
  {
    if (c < '0' || c > '9')
      return false;
    value = value * 10 + static_cast<unsigned long>(c - '0');
  }
  if (value < 1 || value > 65535)
    return false;
  port = static_cast<uint16_t>(value);
  return true;
}

} // namespace

Network::Network(std::string _type, uint32_t _fc, uint32_t _fs,
  std::string _path, bool *_saveIq, std::string _host, uint16_t _port,
  iqstream::Hello settings, bool _verbose)
  : Source(_type, _fc, _fs, _path, _saveIq), host(std::move(_host)),
    port(_port), verbose(_verbose), tuning(settings), reportedFc(_fc),
    readBuffer(kReadChunk)
{
  tuning.fs = _fs;
  tuning.fc = _fc;
  if (::pipe(wakePipe) != 0)
  {
    throw std::runtime_error(std::string("Network: cannot create a pipe: ")
      + std::strerror(errno));
  }
  set_flags(wakePipe[0]);
  set_flags(wakePipe[1]);
}

Network::~Network()
{
  for (const int fd : wakePipe)
  {
    if (fd >= 0)
      ::close(fd);
  }
}

void Network::start()
{
  log_info("Capture from the IQ stream server at " + host + ":"
    + std::to_string(port));
}

void Network::stop()
{
  stopRequested.store(true);
  wake();
}

void Network::wake()
{
  if (wakePipe[1] >= 0)
  {
    const char byte = 1;
    const ssize_t written = ::write(wakePipe[1], &byte, 1);
    (void)written;
  }
}

void Network::process(IqData *buffer1, IqData *buffer2)
{
  milliseconds delay = kFirstRetry;
  while (!stopRequested.load())
  {
    if (verbose)
      log_info("Connecting to " + host + ":" + std::to_string(port));
    std::string error;
    const int fd = connect_socket(error);
    bool streamed = false;
    if (fd >= 0)
      streamed = run_connection(fd, buffer1, buffer2);
    else if (!stopRequested.load())
      note_failure("Cannot connect to " + host + ":" + std::to_string(port) + ": " + error);
    if (stopRequested.load())
      break;
    if (streamed)
      delay = kFirstRetry;
    wait(delay);
    delay = std::min(delay * 2, kMaxRetry);
  }
}

void Network::wait(milliseconds delay)
{
  const Clock::time_point deadline = Clock::now() + delay;
  while (!stopRequested.load())
  {
    const auto left = std::chrono::duration_cast<milliseconds>(deadline - Clock::now());
    if (left.count() <= 0)
      return;
    pollfd p{wakePipe[0], POLLIN, 0};
    ::poll(&p, 1, static_cast<int>(left.count()));
    drain_pipe(wakePipe[0]);
  }
}

int Network::connect_socket(std::string &error)
{
  // Non-blocking connect, so stop() can end the wait for a slow peer.
  auto finish = [this](int fd) -> int {
    const Clock::time_point deadline = Clock::now() + milliseconds(kConnectTimeoutMs);
    for (;;)
    {
      if (stopRequested.load())
        return ECANCELED;
      const auto left = std::chrono::duration_cast<milliseconds>(deadline - Clock::now());
      if (left.count() <= 0)
        return ETIMEDOUT;
      pollfd fds[2] = {{fd, POLLOUT, 0}, {wakePipe[0], POLLIN, 0}};
      if (::poll(fds, 2, static_cast<int>(left.count())) < 0 && errno != EINTR)
        return errno;
      if (fds[1].revents & POLLIN)
        drain_pipe(wakePipe[0]);
      if (fds[0].revents & (POLLOUT | POLLERR | POLLHUP))
      {
        int status = 0;
        socklen_t length = sizeof(status);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &status, &length) != 0)
          return errno;
        return status;
      }
    }
  };

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICSERV;
  addrinfo *result = nullptr;
  const std::string service = std::to_string(port);
  const int rc = ::getaddrinfo(host.c_str(), service.c_str(), &hints, &result);
  if (rc != 0)
  {
    error = std::string("cannot resolve the host: ") + ::gai_strerror(rc);
    return -1;
  }
  int connected = -1;
  error = "no address";
  for (addrinfo *ai = result; ai != nullptr && connected < 0 && !stopRequested.load();
       ai = ai->ai_next)
  {
    const int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0)
    {
      error = std::strerror(errno);
      continue;
    }
    set_socket_flags(fd);
    int status = 0;
    if (::connect(fd, ai->ai_addr, ai->ai_addrlen) != 0)
    {
      status = errno;
      if (status == EINPROGRESS || status == EINTR)
        status = finish(fd);
    }
    if (status == 0)
      connected = fd;
    else
    {
      error = std::strerror(status);
      ::close(fd);
    }
  }
  ::freeaddrinfo(result);
  return connected;
}

bool Network::run_connection(int fd, IqData *buffer1, IqData *buffer2)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    connection++;
    appliedGeneration = 0;
    pending.clear();
    outbox.clear();
    sendBuffer.clear();
    sendOffset = 0;
    // The current tuning, so a reconnect keeps every applied retune.
    iqstream::encode_hello(sendBuffer, tuning);
  }
  decoder.reset();
  expectedSeq = 0;
  bool streamed = false;
  std::string error;
  Clock::time_point lastData = Clock::now();

  while (error.empty() && !stopRequested.load())
  {
    {
      std::lock_guard<std::mutex> lock(mutex);
      sendBuffer.insert(sendBuffer.end(), outbox.begin(), outbox.end());
      outbox.clear();
    }
    if (sendOffset < sendBuffer.size() && !flush(fd, error))
      break;

    pollfd fds[2] = {{fd, POLLIN, 0}, {wakePipe[0], POLLIN, 0}};
    if (sendOffset < sendBuffer.size())
      fds[0].events |= POLLOUT;
    const int ready = ::poll(fds, 2, kPollTimeoutMs);
    if (ready < 0 && errno != EINTR)
    {
      error = std::string("poll failed: ") + std::strerror(errno);
      break;
    }
    if (ready > 0 && (fds[1].revents & POLLIN))
      drain_pipe(wakePipe[0]);

    if (ready > 0 && (fds[0].revents & (POLLIN | POLLHUP | POLLERR)))
    {
      for (int reads = 0; reads < kReadsPerPoll && error.empty() && !stopRequested.load(); reads++)
      {
        const ssize_t n = ::recv(fd, readBuffer.data(), readBuffer.size(), 0);
        if (n == 0)
        {
          error = "the server closed the connection";
          break;
        }
        if (n < 0)
        {
          if (errno == EINTR)
            continue;
          if (errno != EAGAIN && errno != EWOULDBLOCK)
            error = std::string("receive failed: ") + std::strerror(errno);
          break;
        }
        lastData = Clock::now();
        decoder.feed(readBuffer.data(), static_cast<size_t>(n));
        while (error.empty())
        {
          const iqstream::Decoder::Status status = decoder.next(message);
          if (status == iqstream::Decoder::Status::NeedMore)
            break;
          if (status == iqstream::Decoder::Status::Invalid)
          {
            error = "protocol error: " + decoder.error();
            break;
          }
          if (message.type == iqstream::MessageType::Error)
          {
            error = std::string("server error ") + iqstream::error_name(message.error.code)
              + " (" + std::to_string(message.error.code) + "): " + message.error.detail;
          }
          else if (message.type != iqstream::MessageType::Data)
            error = "protocol error: the server sent a client message";
          else if (handle_data(buffer1, buffer2, error) && !streamed)
          {
            streamed = true;
            failing = false;
            log_info("Streaming from " + host + ":" + std::to_string(port) + " at "
              + std::to_string(message.data.fs) + " Hz, fc "
              + std::to_string(message.data.fc) + " Hz");
          }
        }
      }
    }
    if (error.empty() && Clock::now() - lastData > kIdleTimeout)
      error = "no data from the server for 10 s";
  }

  ::close(fd);
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (streaming)
    {
      overloadBaseA += lastFrame.overloadCountA;
      overloadBaseB += lastFrame.overloadCountB;
    }
    streaming = false;
    pending.clear();
    outbox.clear();
  }
  tuneApplied.notify_all();
  if (!error.empty() && !stopRequested.load())
    note_failure("Lost " + host + ":" + std::to_string(port) + ": " + error);
  return streamed;
}

bool Network::handle_data(IqData *buffer1, IqData *buffer2, std::string &error)
{
  const iqstream::DataInfo &info = message.data;
  if (info.fs != fs)
  {
    error = "the server streams at fs " + std::to_string(info.fs)
      + " Hz, configured fs is " + std::to_string(fs) + " Hz";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (info.tuneGeneration != appliedGeneration)
    {
      const auto tune = pending.find(info.tuneGeneration);
      if (tune != pending.end())
      {
        // One of our TUNEs is applied, possibly after retune() gave up on
        // it: the frame's fc is now the current fc.
        fc = info.fc;
        tuning.fc = info.fc;
        tuning.gainReductionA = tune->second.gainReductionA;
        tuning.gainReductionB = tune->second.gainReductionB;
        tuning.lnaState = tune->second.lnaState;
        appliedGeneration = info.tuneGeneration;
        pending.erase(pending.begin(), std::next(tune));
        tuneApplied.notify_all();
      }
    }
    if (info.fc != fc)
    {
      error = "the server streams at fc " + std::to_string(info.fc)
        + " Hz, current fc is " + std::to_string(fc) + " Hz";
      return false;
    }
    lastFrame = info;
    streaming = true;
  }

  if (info.seq != expectedSeq)
    note_gap(expectedSeq, info.seq);
  expectedSeq = info.seq + info.nSamples;

  const int16_t *samples = message.samples.data();
  const size_t n = info.nSamples;
  buffer1->lock();
  buffer2->lock();
  for (size_t i = 0; i < 4 * n; i += 4)
  {
    buffer1->push_back({(double)samples[i], (double)samples[i + 1]});
    buffer2->push_back({(double)samples[i + 2], (double)samples[i + 3]});
  }
  buffer1->unlock();
  buffer2->unlock();

  if (saveIq != nullptr && *saveIq)
  {
    std::lock_guard<std::mutex> lock(saveIqMutex);
    if (saveIqFile.is_open())
    {
      saveIqFile.write(reinterpret_cast<const char *>(samples), sizeof(int16_t) * 4 * n);
      if (!saveIqFile)
      {
        log_error("Error: writing the IQ save file failed, saving stopped");
        saveIqFile.close();
      }
    }
  }
  samplesReceived.fetch_add(n);
  return true;
}

bool Network::flush(int fd, std::string &error)
{
  while (sendOffset < sendBuffer.size())
  {
    const ssize_t n = ::send(fd, sendBuffer.data() + sendOffset,
      sendBuffer.size() - sendOffset, kSendFlags);
    if (n < 0)
    {
      if (errno == EINTR)
        continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK)
        return true;
      error = std::string("send failed: ") + std::strerror(errno);
      return false;
    }
    sendOffset += static_cast<size_t>(n);
  }
  sendBuffer.clear();
  sendOffset = 0;
  return true;
}

void Network::note_failure(const std::string &why)
{
  const Clock::time_point now = Clock::now();
  if (!failing)
  {
    failing = true;
    failuresUnlogged = 0;
    lastFailureLog = now;
    log_error(why + "; reconnecting");
  }
  else if (now - lastFailureLog >= kLogInterval)
  {
    log_error(why + "; still reconnecting, " + std::to_string(failuresUnlogged)
      + " more failures since the last report");
    failuresUnlogged = 0;
    lastFailureLog = now;
  }
  else
    failuresUnlogged++;
}

void Network::note_gap(uint64_t expected, uint64_t seq)
{
  const uint64_t total = gapCount.fetch_add(1) + 1;
  const Clock::time_point now = Clock::now();
  if (gapLogged && now - lastGapLog < kLogInterval)
    return;
  gapLogged = true;
  lastGapLog = now;
  log_error("Samples lost: seq " + std::to_string(seq) + " where "
    + std::to_string(expected) + " was due, " + std::to_string(total) + " gaps so far");
}

bool Network::retune(uint32_t _fc, int gainReductionA, int gainReductionB,
  int lnaState, bool &fcChanged)
{
  fcChanged = false;
  std::unique_lock<std::mutex> lock(mutex);
  if (!streaming)
  {
    log_error("Retune rejected: not streaming");
    return false;
  }
  const uint64_t current = connection;
  if (++lastGeneration == 0)
    lastGeneration = 1;
  const uint32_t generation = lastGeneration;
  const iqstream::Tune tune{generation, _fc, gainReductionA, gainReductionB, lnaState};
  if (pending.size() >= kMaxPendingTunes)
    pending.erase(pending.begin());
  pending[generation] = tune;
  iqstream::encode_tune(outbox, tune);
  wake();
  tuneApplied.wait_for(lock, kTuneTimeout, [&] {
    return connection != current || !streaming || appliedGeneration >= generation;
  });
  if (connection != current || appliedGeneration < generation)
  {
    log_error("Retune to " + std::to_string(_fc) + " Hz not applied by the server within 2 s");
    return false;
  }
  fcChanged = fc != reportedFc;
  reportedFc = fc;
  return true;
}

bool Network::get_overload(bool &overloadA, bool &overloadB)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (!streaming)
    return false;
  overloadA = (lastFrame.flags & iqstream::kFlagOverloadA) != 0;
  overloadB = (lastFrame.flags & iqstream::kFlagOverloadB) != 0;
  return true;
}

bool Network::get_overload_counts(unsigned long &countA, unsigned long &countB)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (!streaming)
    return false;
  countA = overloadBaseA + lastFrame.overloadCountA;
  countB = overloadBaseB + lastFrame.overloadCountB;
  return true;
}

bool Network::get_peak_dbfs(double &dbfsA, double &dbfsB)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (!streaming)
    return false;
  dbfsA = lastFrame.peakCentiDbA / 100.0;
  dbfsB = lastFrame.peakCentiDbB / 100.0;
  return true;
}

void Network::replay(IqData *buffer1, IqData *buffer2, std::string file, bool loop)
{
  (void)loop;
  FILE *replayFile = std::fopen(file.c_str(), "rb");
  if (replayFile == nullptr)
  {
    log_error("Error: cannot open replay file " + file + ": " + std::strerror(errno));
    return;
  }
  int16_t sample[4];
  while (std::fread(sample, sizeof(int16_t), 4, replayFile) == 4)
  {
    buffer1->lock();
    buffer2->lock();
    if (buffer1->get_length() < buffer1->get_n())
    {
      buffer1->push_back({(double)sample[0], (double)sample[1]});
      buffer2->push_back({(double)sample[2], (double)sample[3]});
    }
    buffer1->unlock();
    buffer2->unlock();
  }
  std::fclose(replayFile);
}

uint64_t Network::samples_received() const
{
  return samplesReceived.load();
}

uint64_t Network::gaps() const
{
  return gapCount.load();
}

std::string resolve_capture_type(const std::string &configType)
{
  const char *value = env_value("BLAH2_CAPTURE_TYPE");
  return value != nullptr ? std::string(value) : configType;
}

void resolve_capture_address(const std::string &configHost, long configPort,
  std::string &host, uint16_t &port)
{
  const char *envHost = env_value("BLAH2_CAPTURE_HOST");
  if (envHost != nullptr)
    host = envHost;
  else if (!configHost.empty())
    host = configHost;
  else
    host = kDefaultHost;

  const char *envPort = env_value("BLAH2_CAPTURE_PORT");
  if (envPort != nullptr)
  {
    if (parse_port(envPort, port))
      return;
    std::cerr << "[Network] Ignoring BLAH2_CAPTURE_PORT=\"" << envPort
      << "\": not a port number (1-65535)" << std::endl;
  }
  if (configPort != 0)
  {
    if (configPort >= 1 && configPort <= 65535)
    {
      port = static_cast<uint16_t>(configPort);
      return;
    }
    std::cerr << "[Network] Ignoring capture.device.port " << configPort
      << ": not a port number (1-65535)" << std::endl;
  }
  port = kDefaultPort;
}
