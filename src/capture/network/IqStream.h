/// @file IqStream.h
/// @brief IQ stream protocol, version 1: two-channel int16 IQ over TCP from a
/// server that owns the radio to blah2. Encoders and an incremental decoder.
/// See docs/iq-stream.md, which is the byte layout this file implements.
/// @details Every message is a 16-byte header then a payload, little-endian
/// on the wire whatever the host. Any change to a layout bumps kVersion, and a
/// version 1 decoder rejects every other version.

#ifndef IQSTREAM_H
#define IQSTREAM_H

#include <cstddef>
#include <stdint.h>
#include <string>
#include <vector>

namespace iqstream
{

constexpr char kMagic[4] = {'R', 'I', 'Q', 'S'};
constexpr uint16_t kVersion = 1;
constexpr size_t kHeaderSize = 16;
constexpr size_t kHelloSize = 32;
constexpr size_t kTuneSize = 20;
constexpr size_t kDataHeaderSize = 48;
/// @brief Largest DATA frame, in samples per channel.
constexpr uint32_t kMaxSamplesPerFrame = 262144;
/// @brief Bytes per sample on the wire: int16 I_A, Q_A, I_B, Q_B.
constexpr size_t kBytesPerSample = 8;
/// @brief Longest ERROR detail, in bytes.
constexpr size_t kMaxErrorDetail = 1024;
constexpr uint16_t kChannels = 2;
/// @brief DATA format 1: int16 samples interleaved I_A, Q_A, I_B, Q_B.
constexpr uint16_t kFormatInt16 = 1;

/// @brief DATA flags.
constexpr uint32_t kFlagOverloadA = 1u << 0;
constexpr uint32_t kFlagOverloadB = 1u << 1;

/// @brief Peak level sent when there is none, or it is below -200 dBFS.
constexpr int32_t kPeakFloorCentiDb = -20000;

/// @brief ERROR codes.
constexpr uint32_t kErrorBusy = 1;
constexpr uint32_t kErrorApiMissing = 2;
constexpr uint32_t kErrorApiError = 3;
constexpr uint32_t kErrorNoDevice = 4;
constexpr uint32_t kErrorBadSettings = 5;
constexpr uint32_t kErrorDeviceError = 6;

enum class MessageType : uint16_t
{
  Hello = 1,
  Tune = 2,
  Data = 3,
  Error = 4
};

/// @brief Client to server, first message: the tuner settings to open with.
struct Hello
{
  uint32_t fs = 0;
  uint32_t fc = 0;
  int32_t agcSetPoint = 0;
  int32_t bandwidthNumber = 0;
  int32_t gainReductionA = 0;
  int32_t gainReductionB = 0;
  int32_t lnaState = 0;
  bool dabNotch = false;
  bool rfNotch = false;
};

/// @brief Client to server: a live retune. The server reports it applied by
/// carrying generation in DATA.tuneGeneration.
struct Tune
{
  uint32_t generation = 0;
  uint32_t fc = 0;
  int32_t gainReductionA = 0;
  int32_t gainReductionB = 0;
  int32_t lnaState = 0;
};

/// @brief Server to client: everything in a DATA frame but the samples.
/// channels (2) and format (1) are fixed in version 1 and not carried here.
struct DataInfo
{
  /// @brief Index of the frame's first sample per channel since the stream
  /// started. A jump means samples were dropped.
  uint64_t seq = 0;
  uint32_t fs = 0;
  uint32_t fc = 0;
  /// @brief Samples per channel, at most kMaxSamplesPerFrame.
  uint32_t nSamples = 0;
  /// @brief kFlagOverloadA | kFlagOverloadB.
  uint32_t flags = 0;
  uint32_t overloadCountA = 0;
  uint32_t overloadCountB = 0;
  /// @brief Highest peak level on A over the last second of the stream, centi-dBFS (0 = full scale).
  int32_t peakCentiDbA = kPeakFloorCentiDb;
  int32_t peakCentiDbB = kPeakFloorCentiDb;
  /// @brief Generation of the last TUNE applied, 0 before any.
  uint32_t tuneGeneration = 0;
};

/// @brief Server to client, then the server closes.
struct Error
{
  uint32_t code = 0;
  /// @brief UTF-8, at most kMaxErrorDetail bytes.
  std::string detail;
};

/// @brief One decoded message. Only the member matching type is filled in.
struct Message
{
  MessageType type = MessageType::Hello;
  Hello hello;
  Tune tune;
  DataInfo data;
  /// @brief DATA samples, 4 * data.nSamples int16: I_A, Q_A, I_B, Q_B.
  std::vector<int16_t> samples;
  Error error;
};

/// @brief Append one complete HELLO message to out.
void encode_hello(std::vector<uint8_t> &out, const Hello &hello);

/// @brief Append one complete TUNE message to out.
void encode_tune(std::vector<uint8_t> &out, const Tune &tune);

/// @brief Append one complete DATA message to out.
/// @param samples 4 * info.nSamples int16, interleaved I_A, Q_A, I_B, Q_B.
/// @return False, appending nothing, if info.nSamples is above the cap.
bool encode_data(std::vector<uint8_t> &out, const DataInfo &info,
  const int16_t *samples);

/// @brief Append one complete ERROR message to out. A detail longer than
/// kMaxErrorDetail is cut at a UTF-8 character boundary.
void encode_error(std::vector<uint8_t> &out, const Error &error);

/// @brief Peak level in dBFS to the DATA field: centi-dB, rounded, clamped to
/// [kPeakFloorCentiDb, 20000]; NaN gives the floor.
int32_t peak_to_centi_db(double dbfs);

/// @brief Protocol name of an ERROR code: "busy", "api-missing", "api-error",
/// "no-device", "bad-settings", "device-error", or "unknown".
const char *error_name(uint32_t code);

/// @brief Server state an ERROR code puts the server in: "api-missing",
/// "api-error", "no-device" or "device-error"; "waiting" for any other code,
/// since busy and bad-settings leave the server ready for the next client.
const char *error_state(uint32_t code);

/// @class Decoder
/// @brief Splits a byte stream into messages, whatever the read boundaries.
/// @details feed() the bytes of each read, then call next() until it returns
/// NeedMore. A message split across reads is kept until it completes; several
/// messages in one read come out one per call. Every header is validated
/// before its payload is waited for, so a hostile length never makes it hold
/// more than one capped message plus what was fed. The first protocol error
/// is final: next() keeps returning Invalid until reset().
class Decoder
{
public:
  enum class Status
  {
    /// @brief No complete message buffered yet.
    NeedMore,
    /// @brief A message was decoded into the argument.
    Message,
    /// @brief The stream broke the protocol; see error(). Drop the connection.
    Invalid
  };

  /// @brief Append bytes received from the peer.
  void feed(const uint8_t *bytes, size_t n);

  /// @brief Decode the next complete message.
  /// @param message Filled in when the result is Status::Message. Its samples
  /// vector keeps its capacity between calls, so reuse one Message.
  Status next(Message &message);

  /// @brief Why the stream was rejected; empty until it is.
  const std::string &error() const { return reason; }

  /// @brief Bytes held that are not yet part of a returned message.
  size_t buffered() const { return buffer.size() - consumed; }

  /// @brief Forget everything, for a new connection.
  void reset();

private:
  Status fail(const std::string &why);

  std::vector<uint8_t> buffer;
  size_t consumed = 0;
  std::string reason;
};

} // namespace iqstream

#endif
