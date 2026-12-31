#include "IqStream.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace iqstream
{

namespace
{

// Every multi-byte field is written and read byte by byte, so the wire is
// little-endian on any host.
void put_u16(std::vector<uint8_t> &out, uint16_t v)
{
  out.push_back(static_cast<uint8_t>(v));
  out.push_back(static_cast<uint8_t>(v >> 8));
}

void put_u32(std::vector<uint8_t> &out, uint32_t v)
{
  for (int shift = 0; shift < 32; shift += 8)
    out.push_back(static_cast<uint8_t>(v >> shift));
}

void put_u64(std::vector<uint8_t> &out, uint64_t v)
{
  for (int shift = 0; shift < 64; shift += 8)
    out.push_back(static_cast<uint8_t>(v >> shift));
}

void put_i32(std::vector<uint8_t> &out, int32_t v)
{
  put_u32(out, static_cast<uint32_t>(v));
}

uint16_t get_u16(const uint8_t *p)
{
  return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t get_u32(const uint8_t *p)
{
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
    | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t get_u64(const uint8_t *p)
{
  return static_cast<uint64_t>(get_u32(p))
    | (static_cast<uint64_t>(get_u32(p + 4)) << 32);
}

int32_t get_i32(const uint8_t *p)
{
  return static_cast<int32_t>(get_u32(p));
}

void put_header(std::vector<uint8_t> &out, MessageType type, uint32_t payloadLen)
{
  out.insert(out.end(), kMagic, kMagic + sizeof(kMagic));
  put_u16(out, kVersion);
  put_u16(out, static_cast<uint16_t>(type));
  put_u32(out, payloadLen);
  put_u32(out, 0);
}

// Samples are int16 in host order in memory; a plain copy is the wire format
// only on a little-endian host.
void put_samples(std::vector<uint8_t> &out, const int16_t *samples, size_t count)
{
  const size_t at = out.size();
  out.resize(at + 2 * count);
  uint8_t *p = out.data() + at;
  if constexpr (std::endian::native == std::endian::little)
  {
    if (count > 0)
      std::memcpy(p, samples, 2 * count);
  }
  else
  {
    for (size_t i = 0; i < count; i++)
    {
      const uint16_t v = static_cast<uint16_t>(samples[i]);
      p[2 * i] = static_cast<uint8_t>(v);
      p[2 * i + 1] = static_cast<uint8_t>(v >> 8);
    }
  }
}

void get_samples(const uint8_t *p, size_t count, std::vector<int16_t> &samples)
{
  samples.resize(count);
  if constexpr (std::endian::native == std::endian::little)
  {
    if (count > 0)
      std::memcpy(samples.data(), p, 2 * count);
  }
  else
  {
    for (size_t i = 0; i < count; i++)
      samples[i] = static_cast<int16_t>(get_u16(p + 2 * i));
  }
}

constexpr size_t kMaxDataPayload = kDataHeaderSize
  + kBytesPerSample * static_cast<size_t>(kMaxSamplesPerFrame);

} // namespace

void encode_hello(std::vector<uint8_t> &out, const Hello &hello)
{
  put_header(out, MessageType::Hello, kHelloSize);
  put_u32(out, hello.fs);
  put_u32(out, hello.fc);
  put_i32(out, hello.agcSetPoint);
  put_i32(out, hello.bandwidthNumber);
  put_i32(out, hello.gainReductionA);
  put_i32(out, hello.gainReductionB);
  put_i32(out, hello.lnaState);
  out.push_back(hello.dabNotch ? 1 : 0);
  out.push_back(hello.rfNotch ? 1 : 0);
  put_u16(out, 0);
}

void encode_tune(std::vector<uint8_t> &out, const Tune &tune)
{
  put_header(out, MessageType::Tune, kTuneSize);
  put_u32(out, tune.generation);
  put_u32(out, tune.fc);
  put_i32(out, tune.gainReductionA);
  put_i32(out, tune.gainReductionB);
  put_i32(out, tune.lnaState);
}

bool encode_data(std::vector<uint8_t> &out, const DataInfo &info,
  const int16_t *samples)
{
  if (info.nSamples > kMaxSamplesPerFrame)
    return false;
  const size_t payload = kDataHeaderSize + kBytesPerSample * info.nSamples;
  out.reserve(out.size() + kHeaderSize + payload);
  put_header(out, MessageType::Data, static_cast<uint32_t>(payload));
  put_u64(out, info.seq);
  put_u32(out, info.fs);
  put_u32(out, info.fc);
  put_u16(out, kChannels);
  put_u16(out, kFormatInt16);
  put_u32(out, info.nSamples);
  put_u32(out, info.flags);
  put_u32(out, info.overloadCountA);
  put_u32(out, info.overloadCountB);
  put_i32(out, info.peakCentiDbA);
  put_i32(out, info.peakCentiDbB);
  put_u32(out, info.tuneGeneration);
  put_samples(out, samples, 4 * static_cast<size_t>(info.nSamples));
  return true;
}

void encode_error(std::vector<uint8_t> &out, const Error &error)
{
  size_t length = std::min(error.detail.size(), kMaxErrorDetail);
  // Back off a cut that would split a multi-byte character.
  if (length < error.detail.size())
    while (length > 0 && (static_cast<uint8_t>(error.detail[length]) & 0xC0) == 0x80)
      length--;
  put_header(out, MessageType::Error, static_cast<uint32_t>(4 + length));
  put_u32(out, error.code);
  out.insert(out.end(), error.detail.begin(), error.detail.begin() + length);
}

int32_t peak_to_centi_db(double dbfs)
{
  if (std::isnan(dbfs))
    return kPeakFloorCentiDb;
  const double centi = std::round(dbfs * 100.0);
  if (centi <= kPeakFloorCentiDb)
    return kPeakFloorCentiDb;
  if (centi >= 20000.0)
    return 20000;
  return static_cast<int32_t>(centi);
}

const char *error_name(uint32_t code)
{
  switch (code)
  {
    case kErrorBusy: return "busy";
    case kErrorApiMissing: return "api-missing";
    case kErrorApiError: return "api-error";
    case kErrorNoDevice: return "no-device";
    case kErrorBadSettings: return "bad-settings";
    case kErrorDeviceError: return "device-error";
    default: return "unknown";
  }
}

const char *error_state(uint32_t code)
{
  switch (code)
  {
    case kErrorApiMissing:
    case kErrorApiError:
    case kErrorNoDevice:
    case kErrorDeviceError:
      return error_name(code);
    default:
      return "waiting";
  }
}

void Decoder::feed(const uint8_t *bytes, size_t n)
{
  if (!reason.empty() || n == 0)
    return;
  if (consumed > 0)
  {
    buffer.erase(buffer.begin(), buffer.begin() + consumed);
    consumed = 0;
  }
  buffer.insert(buffer.end(), bytes, bytes + n);
}

Decoder::Status Decoder::fail(const std::string &why)
{
  reason = why;
  return Status::Invalid;
}

Decoder::Status Decoder::next(Message &message)
{
  if (!reason.empty())
    return Status::Invalid;
  const size_t have = buffer.size() - consumed;
  if (have < kHeaderSize)
    return Status::NeedMore;

  // The header is checked in full before any payload is waited for.
  const uint8_t *header = buffer.data() + consumed;
  if (std::memcmp(header, kMagic, sizeof(kMagic)) != 0)
    return fail("bad magic");
  const uint16_t version = get_u16(header + 4);
  if (version != kVersion)
    return fail("unsupported version " + std::to_string(version));
  const uint16_t type = get_u16(header + 6);
  const uint32_t length = get_u32(header + 8);
  if (get_u32(header + 12) != 0)
    return fail("reserved header field is not zero");
  switch (static_cast<MessageType>(type))
  {
    case MessageType::Hello:
      if (length != kHelloSize)
        return fail("HELLO payload_len " + std::to_string(length) + ", expected 32");
      break;
    case MessageType::Tune:
      if (length != kTuneSize)
        return fail("TUNE payload_len " + std::to_string(length) + ", expected 20");
      break;
    case MessageType::Data:
      if (length < kDataHeaderSize || length > kMaxDataPayload)
        return fail("DATA payload_len " + std::to_string(length) + " outside 48.."
          + std::to_string(kMaxDataPayload));
      break;
    case MessageType::Error:
      if (length < 4 || length > 4 + kMaxErrorDetail)
        return fail("ERROR payload_len " + std::to_string(length) + " outside 4..1028");
      break;
    default:
      return fail("unknown message type " + std::to_string(type));
  }
  if (have < kHeaderSize + length)
    return Status::NeedMore;

  const uint8_t *p = header + kHeaderSize;
  message.type = static_cast<MessageType>(type);
  switch (message.type)
  {
    case MessageType::Hello:
      if (get_u16(p + 30) != 0)
        return fail("reserved HELLO field is not zero");
      message.hello.fs = get_u32(p);
      message.hello.fc = get_u32(p + 4);
      message.hello.agcSetPoint = get_i32(p + 8);
      message.hello.bandwidthNumber = get_i32(p + 12);
      message.hello.gainReductionA = get_i32(p + 16);
      message.hello.gainReductionB = get_i32(p + 20);
      message.hello.lnaState = get_i32(p + 24);
      message.hello.dabNotch = p[28] != 0;
      message.hello.rfNotch = p[29] != 0;
      break;
    case MessageType::Tune:
      message.tune.generation = get_u32(p);
      message.tune.fc = get_u32(p + 4);
      message.tune.gainReductionA = get_i32(p + 8);
      message.tune.gainReductionB = get_i32(p + 12);
      message.tune.lnaState = get_i32(p + 16);
      break;
    case MessageType::Data:
    {
      const uint16_t channels = get_u16(p + 16);
      const uint16_t format = get_u16(p + 18);
      const uint32_t n = get_u32(p + 20);
      if (channels != kChannels)
        return fail("DATA channels " + std::to_string(channels) + ", expected 2");
      if (format != kFormatInt16)
        return fail("DATA format " + std::to_string(format) + ", expected 1");
      if (n > kMaxSamplesPerFrame)
        return fail("DATA n_samples " + std::to_string(n) + " above the cap");
      if (length != kDataHeaderSize + kBytesPerSample * static_cast<size_t>(n))
        return fail("DATA payload_len " + std::to_string(length)
          + " does not match n_samples " + std::to_string(n));
      DataInfo &info = message.data;
      info.seq = get_u64(p);
      info.fs = get_u32(p + 8);
      info.fc = get_u32(p + 12);
      info.nSamples = n;
      info.flags = get_u32(p + 24);
      info.overloadCountA = get_u32(p + 28);
      info.overloadCountB = get_u32(p + 32);
      info.peakCentiDbA = get_i32(p + 36);
      info.peakCentiDbB = get_i32(p + 40);
      info.tuneGeneration = get_u32(p + 44);
      get_samples(p + kDataHeaderSize, 4 * static_cast<size_t>(n), message.samples);
      break;
    }
    case MessageType::Error:
      message.error.code = get_u32(p);
      message.error.detail.assign(reinterpret_cast<const char *>(p + 4), length - 4);
      break;
  }
  consumed += kHeaderSize + length;
  return Status::Message;
}

void Decoder::reset()
{
  buffer.clear();
  consumed = 0;
  reason.clear();
}

} // namespace iqstream
