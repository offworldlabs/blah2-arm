/// @file IqStreamServer.h
/// @class IqStreamServer
/// @brief Serves one IqDevice to one IQ stream client at a time over TCP.
/// See docs/iq-stream.md.
/// @details The server listens for the client, or connects to one that
/// listens. Either way the client sends HELLO; the server opens the device
/// with it, runs the device on its own thread, and a pump thread frames what
/// the device pushes as DATA. A frame's peak levels are the highest the device reported
/// over the stream's last second: the 1 s peak blah2 reads from a local
/// RSPduo. Frames wait in a send queue of about one second; when a
/// slow client lets it fill, frames are dropped (DATA.seq jumps) rather than
/// ever stalling the device. DATA.seq also jumps by the samples the device
/// lost. TUNE calls IqDevice::retune() once the device is ready for it, on a
/// thread of its own: an RSPduo's retune can take seconds. One JSON status
/// line per state change, and every 5 s while streaming, goes to statusOut;
/// logs go to stderr.
///
/// The pump uses IqData, so a program linking this also compiles
/// src/data/IqData.cpp (which needs the rapidjson headers).

#ifndef IQSTREAMSERVER_H
#define IQSTREAMSERVER_H

#include "capture/network/IqDevice.h"
#include "capture/network/IqStream.h"
#include "capture/network/Socket.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <ostream>
#include <stdint.h>
#include <string>
#include <thread>
#include <vector>

struct pollfd;

namespace iqstream
{

class IqStreamServer
{
public:
  /// @brief Constructor. No socket is opened until listen() or connect().
  /// @param device The device to serve; must outlive the server.
  /// @param host listen(): host name or address to bind, exactly as given.
  /// connect(): the client's numeric address.
  /// @param port TCP port; for listen(), 0 picks a free one (see port()).
  /// @param statusOut Where the JSON status lines go.
  IqStreamServer(IqDevice &device, std::string host, uint16_t port,
    std::ostream &statusOut = std::cout);

  ~IqStreamServer();

  IqStreamServer(const IqStreamServer &) = delete;
  IqStreamServer &operator=(const IqStreamServer &) = delete;

  /// @brief Resolve the host and bind the first address it gives, with
  /// SO_REUSEADDR (Windows: SO_EXCLUSIVEADDRUSE). Never binds an address
  /// that was not asked for.
  /// @param error Set to the reason on failure.
  /// @return True if listening.
  bool listen(std::string &error);

  /// @brief Instead of listen(): run() connects to a client that listens on
  /// the address, and again whenever the connection ends. Every second while
  /// nobody answers there; 1 s rising to 5 s while the device cannot be opened
  /// or fails within 5 s of it.
  /// @param error Set to the reason on failure: not a numeric address, or
  /// port 0. An address nobody listens on is no failure.
  /// @return True if run() may be called.
  bool connect(std::string &error);

  /// @brief The port bound by listen(), 0 otherwise.
  uint16_t port() const { return boundPort; }

  /// @brief Serve clients until request_stop(). Prints the startup state from
  /// IqDevice::probe() first and state "stopped" last, after the device is
  /// stopped and the client closed. Call after a successful listen()
  /// or connect().
  void run();

  /// @brief Make run() end the session and return. Async-signal-safe and
  /// callable from any thread, before or during run().
  void request_stop();

private:
  struct Frame
  {
    std::vector<uint8_t> bytes;
    uint32_t nSamples;
  };

  struct Lingering
  {
    net::Handle fd;
    std::chrono::steady_clock::time_point deadline;
  };

  /// @brief One IqDevice::status() peak reading, as DATA encodes it.
  struct PeakReading
  {
    std::chrono::steady_clock::time_point at;
    int32_t centiDbA;
    int32_t centiDbB;
  };

  void accept_clients();
  void dial(int revents);
  void note_unreachable(const std::string &why);
  void redial_after_failure();
  void reject_busy(net::Handle fd);
  void read_client();
  void handle(const Message &message);
  void tune_device();
  void open_device(const Hello &hello);
  void write_client();
  void end_session(const std::string &why);
  void close_client(bool afterError);
  void linger(net::Handle fd);
  void service_lingering(const pollfd *fds, size_t count);
  void pump();
  void drain();
  void count_lost(std::atomic<uint64_t> &counter, uint64_t samples);
  void log_lost();
  void enter_error_state(uint32_t code, const std::string &why);
  void publish(bool periodic);
  void wake();

  IqDevice &device;
  std::string host;
  uint16_t addressPort;
  uint16_t boundPort = 0;
  std::ostream &statusOut;
  net::Handle listenFd = net::kInvalid;
  /// @brief Wakes run() out of poll(): a pipe, a socket pair on Windows.
  net::Handle wakePipe[2] = {net::kInvalid, net::kInvalid};
  std::atomic<bool> stopRequested{false};

  // Connecting to the client, on the run() thread.
  bool dialing = false;
  net::Handle dialFd = net::kInvalid;
  std::chrono::steady_clock::time_point dialStarted;
  std::chrono::steady_clock::time_point nextDial;
  std::chrono::seconds redialDelay{1};
  bool unreachable = false;
  std::chrono::steady_clock::time_point unreachableSince;
  std::chrono::steady_clock::time_point unreachableLogged;

  // Session, on the run() thread.
  net::Handle clientFd = net::kInvalid;
  bool streaming = false;
  std::chrono::steady_clock::time_point streamingSince;
  std::chrono::steady_clock::time_point acceptedAt;
  Decoder decoder;
  Message message;
  std::vector<uint8_t> readBuffer;
  std::vector<uint8_t> inflight;
  size_t inflightSent = 0;
  uint32_t inflightSamples = 0;
  std::vector<Lingering> lingering;

  // Device thread and pump.
  std::unique_ptr<IqData> buffer1;
  std::unique_ptr<IqData> buffer2;
  std::thread deviceThread;
  std::thread pumpThread;
  std::atomic<bool> deviceDone{false};
  uint32_t runResult = 0;
  std::string runDetail;
  std::atomic<bool> pumpStop{false};
  /// @brief Last applied TUNE generation (high 32 bits) and the device's fc
  /// (low 32), stored together so a frame never pairs one with the other's
  /// previous value.
  std::atomic<uint64_t> tuning{0};
  uint64_t nextSeq = 0;
  /// @brief DeviceStatus::lost as far as nextSeq includes it.
  uint64_t deviceLost = 0;
  /// @brief Samples were lost since the last frame queued: the next one jumps.
  bool jumping = false;
  std::vector<int16_t> scratch;
  /// @brief The pump's peak readings taken in the last second of this
  /// stream, oldest first; cleared when a stream opens.
  std::deque<PeakReading> peakWindow;

  // TUNEs, run() to tune thread. Only the newest waits, as each sets
  // everything the one before it did.
  std::thread tuneThread;
  std::mutex tuneMutex;
  std::condition_variable tuneSignal;
  bool tuneStop = false;
  bool tuneWaiting = false;
  Tune waitingTune;
  std::chrono::steady_clock::time_point tuneReceived;

  // Send queue, pump to run() thread.
  std::mutex queueMutex;
  std::deque<Frame> queue;
  uint64_t queuedSamples = 0;
  uint64_t queueLimit = 0;

  // Status.
  std::string state = "waiting";
  std::string detail;
  uint64_t samplesSent = 0;
  std::atomic<uint64_t> gaps{0};
  std::atomic<uint64_t> overruns{0};
  uint64_t overrunsLogged = 0;
  /// @brief Samples per channel lost in the device, and dropped from the queue.
  std::atomic<uint64_t> lostInDevice{0};
  std::atomic<uint64_t> lostInQueue{0};
  uint64_t lostLogged = 0;
  std::chrono::steady_clock::time_point nextLostLog;
  bool printedOnce = false;
  std::string lastState;
  std::string lastDetail;
  bool lastClient = false;
  uint32_t lastFs = 0;
  uint32_t lastFc = 0;
  std::chrono::steady_clock::time_point nextStatus;
};

/// @brief Route SIGTERM and SIGINT to server.request_stop(), and ignore
/// SIGPIPE. On Windows the console control events instead: Ctrl+C,
/// Ctrl+Break, console close, logoff and shutdown; for the last three the
/// handler waits up to 4 s for run() to return, as Windows ends the process
/// when it returns. For a program's main(); one server per process.
void install_stop_signals(IqStreamServer &server);

/// @brief Start a thread that reads and discards stdin, and calls
/// server.request_stop() at end of file or on a read error. For a parent
/// without a console, which stops the program by closing its stdin pipe.
/// Call after a successful listen() or connect(), before run(); one server per
/// process.
void stop_on_stdin_eof(IqStreamServer &server);

} // namespace iqstream

#endif
