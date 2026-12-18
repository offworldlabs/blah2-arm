/// @file Network.h
/// @class Network
/// @brief A capture source that receives two-channel IQ over TCP from an IQ
/// stream server: the macOS RSPduo bridge, or the synthetic stand-in. See
/// docs/iq-stream.md.
/// @details process() connects, or with listen set waits for the server to
/// connect, sends HELLO with the tuner settings, and pushes every DATA frame
/// into the buffers the way RspDuo does. Any failure (refused connection, server ERROR, a frame at the wrong fs or fc, a broken
/// stream) drops the connection and retries after 1 s, rising to 5 s; it never
/// exits. Std and sockets only (POSIX or Winsock, see Socket.h), so it also
/// builds outside blah2.

#ifndef NETWORK_H
#define NETWORK_H

#include "capture/Source.h"
#include "capture/network/IqStream.h"
#include "capture/network/Socket.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <stdint.h>
#include <string>
#include <vector>

class Network : public Source
{
private:
  using Clock = std::chrono::steady_clock;

  /// @brief Server host name or address, resolved on every connect; with
  /// listening set, the address to listen on.
  std::string host;

  /// @brief TCP port of the server, or to listen on.
  uint16_t port;

  /// @brief The server connects to this end, not the other way round.
  bool listening;

  /// @brief Enable verbose logging output.
  bool verbose;

  /// @brief Wakes process() out of poll(): written by stop() and retune(). A
  /// pipe; a socket pair on Windows.
  iqstream::net::Handle wakePipe[2] = {iqstream::net::kInvalid, iqstream::net::kInvalid};

  /// @brief Set by stop(); read without a lock, so stop() is signal-safe.
  std::atomic<bool> stopRequested{false};

  /// @brief Samples per channel pushed into the buffers, all connections.
  std::atomic<uint64_t> samplesReceived{0};

  /// @brief seq gaps seen, all connections.
  std::atomic<uint64_t> gapCount{0};

  /// @brief Guards the members below, shared by process() and the callers
  /// of retune() and get_*(). fc (from Source) is guarded by it too.
  mutable std::mutex mutex;

  /// @brief Signalled when a TUNE is seen applied or a connection ends.
  std::condition_variable tuneApplied;

  /// @brief The HELLO for the next connection: the configured settings with
  /// fc and gains as last applied by the server.
  iqstream::Hello tuning;

  /// @brief fc as last reported by retune(), so fcChanged also reports a
  /// TUNE the server applied after an earlier retune() had given up.
  uint32_t reportedFc;

  /// @brief True from the first accepted DATA frame of a connection to its end.
  bool streaming = false;

  /// @brief Counts connections, so a retune() wait knows its stream ended.
  uint64_t connection = 0;

  /// @brief tune_generation of the current connection's frames.
  uint32_t appliedGeneration = 0;

  /// @brief Last TUNE generation sent, never reused within the process.
  uint32_t lastGeneration = 0;

  /// @brief TUNEs sent on this connection and not yet seen applied.
  std::map<uint32_t, iqstream::Tune> pending;

  /// @brief Messages for process() to send on the current connection.
  std::vector<uint8_t> outbox;

  /// @brief Status fields of the last accepted DATA frame.
  iqstream::DataInfo lastFrame;

  /// @brief Overload counts of the connections before this one, so the
  /// reported counts never go backwards when the server restarts them.
  unsigned long overloadBaseA = 0;
  unsigned long overloadBaseB = 0;

  // process() thread only.
  iqstream::net::Handle listenFd = iqstream::net::kInvalid;
  iqstream::Decoder decoder;
  iqstream::Message message;
  std::vector<uint8_t> readBuffer;
  std::vector<uint8_t> sendBuffer;
  size_t sendOffset = 0;
  uint64_t expectedSeq = 0;
  bool failing = false;
  uint64_t failuresUnlogged = 0;
  Clock::time_point lastFailureLog;
  bool gapLogged = false;
  Clock::time_point lastGapLog;

  /// @brief Connect to host:port, giving up early on stop().
  /// @param error Set to the reason on failure.
  /// @return The connected non-blocking socket, or kInvalid.
  iqstream::net::Handle connect_socket(std::string &error);

  /// @brief Wait on host:port for the server to connect, until stop().
  /// @param error Set to the reason on failure.
  /// @return The connected non-blocking socket, or kInvalid.
  iqstream::net::Handle accept_socket(std::string &error);

  /// @brief Run one connection from HELLO until it fails or stop().
  /// @return True if it streamed (accepted at least one DATA frame).
  bool run_connection(iqstream::net::Handle fd, IqData *buffer1, IqData *buffer2);

  /// @brief Validate and push one DATA frame.
  /// @param error Set to the reason when the frame ends the connection.
  /// @return False if the connection must be dropped.
  bool handle_data(IqData *buffer1, IqData *buffer2, std::string &error);

  /// @brief Send what is queued, without blocking.
  /// @return False on a socket error.
  bool flush(iqstream::net::Handle fd, std::string &error);

  /// @brief Log a failure: the first of an outage at once, then at most
  /// once a minute.
  void note_failure(const std::string &why);

  /// @brief Count a seq gap and log it, at most once a minute.
  void note_gap(uint64_t expected, uint64_t seq);

  /// @brief Sleep up to delay, returning early on stop().
  void wait(std::chrono::milliseconds delay);

  /// @brief Wake process() out of poll(). Async-signal-safe.
  void wake();

public:

  /// @brief Constructor.
  /// @param type The capture device type.
  /// @param fc Center frequency (Hz).
  /// @param fs Sampling frequency (Hz).
  /// @param path Absolute path to IQ save location.
  /// @param saveIq True if IQ data to be saved.
  /// @param host Server host name or address.
  /// @param port Server TCP port.
  /// @param settings The tuner settings sent in HELLO; its fs/fc are replaced
  /// by the fs/fc arguments.
  /// @param listen Listen on host:port for the server instead of connecting
  /// to it.
  /// @param verbose Enable verbose logging output.
  /// @return The object.
  Network(std::string type, uint32_t fc, uint32_t fs, std::string path,
    bool *saveIq, std::string host, uint16_t port, iqstream::Hello settings,
    bool listen = false, bool verbose = false);

  /// @brief Destructor. Call only after process() has returned.
  ~Network() override;

  /// @brief Log where samples will come from. The connection is made by
  /// process().
  /// @return Void.
  void start() override;

  /// @brief Make process() return within 1 s. Thread-safe and
  /// async-signal-safe.
  /// @return Void.
  void stop() override;

  /// @brief Connect (or be connected to), send HELLO, push DATA into the buffers, and reconnect
  /// after any failure. Returns only after stop().
  /// @param buffer1 Buffer for reference samples.
  /// @param buffer2 Buffer for surveillance samples.
  /// @return Void.
  void process(IqData *buffer1, IqData *buffer2) override;

  /// @brief Replay a save file (int16 I_A, Q_A, I_B, Q_B per sample), as
  /// RspDuo does.
  /// @param buffer1 Pointer to reference buffer.
  /// @param buffer2 Pointer to surveillance buffer.
  /// @param file Path to file to replay data from.
  /// @param loop Ignored, as in RspDuo.
  /// @return Void.
  void replay(IqData *buffer1, IqData *buffer2, std::string file,
    bool loop) override;

  /// @brief Send TUNE and wait up to 2 s for a DATA frame showing it applied.
  /// @details A TUNE applied after this gave up is still adopted from the
  /// stream, and the next HELLO carries it.
  /// @param fc Center frequency (Hz).
  /// @param gainReductionA Gain reduction for tuner A (dB).
  /// @param gainReductionB Gain reduction for tuner B (dB).
  /// @param lnaState LNA state (shared across both tuners).
  /// @param fcChanged Set true if the applied fc differs from the fc last
  /// reported.
  /// @return True if applied; false at once when not streaming.
  bool retune(uint32_t fc, int gainReductionA, int gainReductionB,
    int lnaState, bool &fcChanged) override;

  /// @brief Overload flags of the last DATA frame.
  /// @return False while not streaming.
  bool get_overload(bool &overloadA, bool &overloadB) override;

  /// @brief Overload onset counts of the last DATA frame, plus those of
  /// earlier connections.
  /// @return False while not streaming.
  bool get_overload_counts(unsigned long &countA, unsigned long &countB) override;

  /// @brief Peak levels of the last DATA frame (dBFS).
  /// @return False while not streaming.
  bool get_peak_dbfs(double &dbfsA, double &dbfsB) override;

  /// @brief Samples per channel received, over all connections.
  uint64_t samples_received() const;

  /// @brief seq gaps seen, over all connections.
  uint64_t gaps() const;
};

/// @brief The capture type to run.
/// @param configType capture.device.type from the config.
/// @return BLAH2_CAPTURE_TYPE when set and non-empty, else configType.
std::string resolve_capture_type(const std::string &configType);

/// @brief The server address for the Network source.
/// @details host: BLAH2_CAPTURE_HOST, else configHost, else "127.0.0.1".
/// port: BLAH2_CAPTURE_PORT, else configPort, else 30120. An empty string or
/// a configPort of 0 counts as unset; an invalid port warns on stderr and
/// falls through to the next source.
/// @param configHost capture.device.host, empty if absent.
/// @param configPort capture.device.port, 0 if absent.
/// @param host Set to the host to connect to.
/// @param port Set to the port to connect to.
void resolve_capture_address(const std::string &configHost, long configPort,
  std::string &host, uint16_t &port);

/// @brief Whether the Network source waits for the server to connect.
/// @param configListen capture.device.listen, false if absent.
/// @return BLAH2_CAPTURE_LISTEN when it is "true" or "false", else
/// configListen; any other non-empty value warns on stderr.
bool resolve_capture_listen(bool configListen);

#endif
