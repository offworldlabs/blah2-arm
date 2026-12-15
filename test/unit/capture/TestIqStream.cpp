// IQ stream protocol v1: every message survives encode and decode with each
// field intact, DATA is laid out on the wire exactly as docs/iq-stream.md
// says, the decoder refuses streams a v1 peer must refuse, and read
// boundaries never change what is decoded.
#include "capture/network/IqStream.h"

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace iqstream;
using Bytes = std::vector<uint8_t>;

static void require(bool condition, const std::string &message)
{
  if (!condition) throw std::runtime_error(message);
}

static void put_u32(Bytes &bytes, size_t offset, uint32_t value)
{
  for (int i = 0; i < 4; i++)
    bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

static Decoder::Status decode(const Bytes &bytes, Message &message, Decoder &decoder)
{
  decoder.feed(bytes.data(), bytes.size());
  return decoder.next(message);
}

static DataInfo sample_data_info()
{
  DataInfo info;
  info.seq = 0x0102030405060708ull;
  info.fs = 2000000;
  info.fc = 204640000;
  info.nSamples = 1;
  info.flags = kFlagOverloadB;
  info.overloadCountA = 7;
  info.overloadCountB = 9;
  info.peakCentiDbA = -1234;
  info.peakCentiDbB = -20000;
  info.tuneGeneration = 5;
  return info;
}

static void require_sample_data(const Message &m, const std::string &where)
{
  require(m.type == MessageType::Data, where + ": type");
  require(m.data.seq == 0x0102030405060708ull && m.data.fs == 2000000
          && m.data.fc == 204640000 && m.data.nSamples == 1, where + ": seq, fs, fc, n");
  require(m.data.flags == kFlagOverloadB && m.data.overloadCountA == 7
          && m.data.overloadCountB == 9, where + ": overload fields");
  require(m.data.peakCentiDbA == -1234 && m.data.peakCentiDbB == -20000
          && m.data.tuneGeneration == 5, where + ": peak and generation");
  require(m.samples == std::vector<int16_t>({1, -2, 32767, -32768}), where + ": samples");
}

static Bytes sample_data()
{
  const int16_t samples[] = {1, -2, 32767, -32768};
  Bytes bytes;
  require(encode_data(bytes, sample_data_info(), samples), "encode_data refused one sample");
  return bytes;
}

int main()
{
  try
  {
    {
      Hello hello;
      hello.fs = 2000000;
      hello.fc = 204640000;
      hello.agcSetPoint = -30;
      hello.bandwidthNumber = 1536;
      hello.gainReductionA = 40;
      hello.gainReductionB = 41;
      hello.lnaState = 4;
      hello.dabNotch = true;
      hello.rfNotch = false;
      Bytes bytes;
      encode_hello(bytes, hello);
      require(bytes.size() == 48, "HELLO is 48 bytes");
      Decoder decoder;
      Message m;
      require(decode(bytes, m, decoder) == Decoder::Status::Message, "HELLO not decoded");
      require(m.type == MessageType::Hello, "HELLO type");
      require(m.hello.fs == 2000000 && m.hello.fc == 204640000, "HELLO fs, fc");
      require(m.hello.agcSetPoint == -30 && m.hello.bandwidthNumber == 1536, "HELLO agc, bandwidth");
      require(m.hello.gainReductionA == 40 && m.hello.gainReductionB == 41
              && m.hello.lnaState == 4, "HELLO gains");
      require(m.hello.dabNotch && !m.hello.rfNotch, "HELLO notches");
      require(decoder.next(m) == Decoder::Status::NeedMore, "HELLO left bytes behind");
      std::printf("PASS HELLO round trip keeps every field\n");
    }

    {
      Tune tune;
      tune.generation = 3;
      tune.fc = 503000000;
      tune.gainReductionA = 30;
      tune.gainReductionB = 35;
      tune.lnaState = 6;
      Bytes bytes;
      encode_tune(bytes, tune);
      require(bytes.size() == 36, "TUNE is 36 bytes");
      Decoder decoder;
      Message m;
      require(decode(bytes, m, decoder) == Decoder::Status::Message, "TUNE not decoded");
      require(m.type == MessageType::Tune && m.tune.generation == 3 && m.tune.fc == 503000000,
              "TUNE generation, fc");
      require(m.tune.gainReductionA == 30 && m.tune.gainReductionB == 35
              && m.tune.lnaState == 6, "TUNE gains");
      std::printf("PASS TUNE round trip keeps every field\n");
    }

    {
      // The documented layout, byte for byte: header, DATA header, then one
      // sample as I_A, Q_A, I_B, Q_B.
      const Bytes expected = {
        0x52, 0x49, 0x51, 0x53, 0x01, 0x00, 0x03, 0x00,
        0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
        0x80, 0x84, 0x1e, 0x00, 0x00, 0x8f, 0x32, 0x0c,
        0x02, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
        0x09, 0x00, 0x00, 0x00, 0x2e, 0xfb, 0xff, 0xff,
        0xe0, 0xb1, 0xff, 0xff, 0x05, 0x00, 0x00, 0x00,
        0x01, 0x00, 0xfe, 0xff, 0xff, 0x7f, 0x00, 0x80,
      };
      const Bytes bytes = sample_data();
      require(bytes == expected, "DATA bytes differ from the documented layout");
      Decoder decoder;
      Message m;
      require(decode(bytes, m, decoder) == Decoder::Status::Message, "DATA not decoded");
      require_sample_data(m, "DATA round trip");
      std::printf("PASS DATA round trip keeps every field and the wire layout\n");
    }

    {
      Bytes bytes;
      encode_error(bytes, {kErrorNoDevice, "RSPduo not found"});
      Decoder decoder;
      Message m;
      require(decode(bytes, m, decoder) == Decoder::Status::Message, "ERROR not decoded");
      require(m.type == MessageType::Error && m.error.code == 4
              && m.error.detail == "RSPduo not found", "ERROR code, detail");
      require(std::string(error_state(m.error.code)) == "no-device", "ERROR state name");
      std::printf("PASS ERROR round trip keeps code and detail\n");
    }

    {
      Bytes bytes;
      encode_tune(bytes, Tune{});
      bytes[0] = 'X';
      Decoder decoder;
      Message m;
      require(decode(bytes, m, decoder) == Decoder::Status::Invalid, "bad magic accepted");
      require(decoder.next(m) == Decoder::Status::Invalid, "rejection did not stick");
      std::printf("PASS bad magic rejected\n");
    }

    {
      Bytes bytes;
      encode_tune(bytes, Tune{});
      bytes[4] = 2;
      Decoder decoder;
      Message m;
      require(decode(bytes, m, decoder) == Decoder::Status::Invalid, "version 2 accepted");
      std::printf("PASS other protocol version rejected\n");
    }

    {
      // n_samples one above the cap, payload_len consistent with it: refused
      // from the headers alone, without waiting for 2 MiB of payload.
      Bytes bytes;
      encode_data(bytes, DataInfo{}, nullptr);
      put_u32(bytes, 8, 48 + 8 * (kMaxSamplesPerFrame + 1));
      put_u32(bytes, 16 + 20, kMaxSamplesPerFrame + 1);
      Decoder decoder;
      Message m;
      require(decode(bytes, m, decoder) == Decoder::Status::Invalid, "DATA above the cap accepted");

      // payload_len that does not match n_samples.
      bytes = sample_data();
      put_u32(bytes, 16 + 20, 2);
      Decoder mismatch;
      require(decode(bytes, m, mismatch) == Decoder::Status::Invalid,
              "DATA with payload_len != 48 + 8 * n_samples accepted");
      std::printf("PASS oversize or inconsistent DATA rejected\n");
    }

    {
      // One message across five reads, two of them inside the header.
      const Bytes data = sample_data();
      const size_t cuts[] = {0, 5, 13, 40, data.size() - 1, data.size()};
      Decoder decoder;
      Message m;
      for (size_t i = 0; i + 1 < sizeof(cuts) / sizeof(cuts[0]); i++)
      {
        decoder.feed(data.data() + cuts[i], cuts[i + 1] - cuts[i]);
        const Decoder::Status expected = cuts[i + 1] == data.size()
          ? Decoder::Status::Message : Decoder::Status::NeedMore;
        require(decoder.next(m) == expected, "split read " + std::to_string(i));
      }
      require_sample_data(m, "split DATA");

      // Two messages in one read come out one at a time.
      Bytes both;
      encode_tune(both, Tune{8, 99000000, 1, 2, 3});
      both.insert(both.end(), data.begin(), data.end());
      decoder.feed(both.data(), both.size());
      require(decoder.next(m) == Decoder::Status::Message && m.type == MessageType::Tune
              && m.tune.generation == 8 && m.tune.fc == 99000000, "first of two");
      require(decoder.next(m) == Decoder::Status::Message, "second of two");
      require_sample_data(m, "second of two");
      require(decoder.next(m) == Decoder::Status::NeedMore, "nothing after the two");
      std::printf("PASS read boundaries do not change what is decoded\n");
    }

    std::printf("All IqStream checks passed\n");
  }
  catch (const std::exception &error)
  {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
  return 0;
}
