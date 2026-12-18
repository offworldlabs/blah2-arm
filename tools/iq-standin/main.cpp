/// @file main.cpp
/// @brief retina-iq-standin: serves a synthetic passive radar scene over the
/// IQ stream protocol (docs/iq-stream.md), so the network capture path can
/// run without a radio. JSON status lines on stdout, logs on stderr.

#include "SyntheticDevice.h"
#include "SyntheticScene.h"
#include "capture/network/IqStreamServer.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#endif

namespace
{

constexpr const char *kDefaultListen = "127.0.0.1:30120";
constexpr int kExitCannotListen = 1;
constexpr int kExitBadArguments = 2;

void print_usage(std::ostream &out)
{
  const SceneSettings defaults;
  out << "Usage: retina-iq-standin [options]\n"
    "\n"
    "Serves a synthetic passive radar scene over the IQ stream protocol, in real\n"
    "time at the fs and fc each client sends in its HELLO. The surveillance\n"
    "channel holds a direct path, one target and receiver noise at "
    << SyntheticScene::kNoiseDb << " dB;\n"
    "levels are powers relative to the reference channel.\n"
    "\n"
    "  --listen HOST:PORT   Address to listen on (default " << kDefaultListen << ")\n"
    "  --connect ADDR:PORT  Connect to a client that listens there instead; a numeric\n"
    "                       address\n"
    "  --delay-samples N    Target delay behind the direct path, samples, 0 to "
    << SyntheticScene::kMaxDelaySamples << "\n"
    "                       (default " << defaults.delaySamples << ")\n"
    "  --doppler-hz HZ      Target Doppler, Hz, inside +-fs/2 (default "
    << defaults.dopplerHz << ")\n"
    "  --target-db DB       Target level, dB, " << SyntheticScene::kMinLevelDb << " to "
    << SyntheticScene::kMaxLevelDb << " (default " << defaults.targetDb << ")\n"
    "  --direct-db DB       Direct path level, dB, " << SyntheticScene::kMinLevelDb << " to "
    << SyntheticScene::kMaxLevelDb << " (default " << defaults.directDb << ")\n"
    "  --seed N             Noise seed; a seed always gives the same samples\n"
    "                       (default " << defaults.seed << ")\n"
    "  --repeat-second      Work out one second of the scene and repeat it, which\n"
    "                       leaves the CPU to the client; the Doppler must be whole Hz\n"
    "  --stop-on-stdin-eof  Stop when stdin is closed (for parents without a console)\n"
    "  --help               Show this help\n"
    "\n"
    "Exit status: 0 after SIGTERM or SIGINT, 1 if it cannot listen (or --connect has\n"
    "no numeric address), 2 for bad arguments.\n";
}

int usage_error(const std::string &message)
{
  std::cerr << "retina-iq-standin: " << message << "\n\n";
  print_usage(std::cerr);
  return kExitBadArguments;
}

bool parse_double(const std::string &text, double min, double max, double &value)
{
  if (text.empty() || std::isspace(static_cast<unsigned char>(text[0])))
    return false;
  errno = 0;
  char *end = nullptr;
  const double parsed = std::strtod(text.c_str(), &end);
  if (errno != 0 || end != text.c_str() + text.size() || !std::isfinite(parsed)
      || parsed < min || parsed > max)
    return false;
  value = parsed;
  return true;
}

bool parse_unsigned(const std::string &text, uint64_t max, uint64_t &value)
{
  // Digits only: strtoull would also take a sign or leading spaces.
  if (text.empty() || !std::isdigit(static_cast<unsigned char>(text[0])))
    return false;
  errno = 0;
  char *end = nullptr;
  const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
  if (errno != 0 || end != text.c_str() + text.size() || parsed > max)
    return false;
  value = parsed;
  return true;
}

/// @brief HOST:PORT, the port last; an IPv6 host may be in brackets.
bool parse_address(const std::string &text, std::string &host, uint16_t &port)
{
  const size_t colon = text.rfind(':');
  if (colon == std::string::npos)
    return false;
  host = text.substr(0, colon);
  if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
    host = host.substr(1, host.size() - 2);
  uint64_t parsed = 0;
  if (host.empty() || !parse_unsigned(text.substr(colon + 1), 65535, parsed))
    return false;
  port = static_cast<uint16_t>(parsed);
  return true;
}

} // namespace

int main(int argc, char **argv)
{
#ifdef _WIN32
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  SceneSettings settings;
  std::string address = kDefaultListen;
  bool connect = false;
  bool repeatSecond = false;
  bool stopOnStdinEof = false;

  for (int i = 1; i < argc; i++)
  {
    const std::string arg = argv[i];
    if (arg == "--help")
    {
      print_usage(std::cout);
      return 0;
    }
    if (arg == "--stop-on-stdin-eof")
    {
      stopOnStdinEof = true;
      continue;
    }
    if (arg == "--repeat-second")
    {
      repeatSecond = true;
      continue;
    }
    // --name value, or --name=value.
    std::string name = arg;
    std::string value;
    const size_t equals = arg.find('=');
    const bool inlineValue = arg.rfind("--", 0) == 0 && equals != std::string::npos;
    if (inlineValue)
    {
      name = arg.substr(0, equals);
      value = arg.substr(equals + 1);
    }
    if (name != "--listen" && name != "--connect" && name != "--delay-samples" && name != "--doppler-hz"
        && name != "--target-db" && name != "--direct-db" && name != "--seed")
      return usage_error("unknown argument: " + arg);
    if (!inlineValue)
    {
      if (i + 1 >= argc)
        return usage_error(name + " needs a value");
      value = argv[++i];
    }

    bool valid = true;
    if (name == "--listen" || name == "--connect")
    {
      std::string host;
      uint16_t port = 0;
      valid = parse_address(value, host, port);
      address = value;
      connect = name == "--connect";
    }
    else if (name == "--delay-samples")
    {
      uint64_t delay = 0;
      valid = parse_unsigned(value, SyntheticScene::kMaxDelaySamples, delay);
      settings.delaySamples = static_cast<uint32_t>(delay);
    }
    else if (name == "--doppler-hz")
    {
      const double limit = SyntheticDevice::kMaxFs / 2.0;
      valid = parse_double(value, -limit, limit, settings.dopplerHz);
    }
    else if (name == "--target-db")
      valid = parse_double(value, SyntheticScene::kMinLevelDb, SyntheticScene::kMaxLevelDb,
        settings.targetDb);
    else if (name == "--direct-db")
      valid = parse_double(value, SyntheticScene::kMinLevelDb, SyntheticScene::kMaxLevelDb,
        settings.directDb);
    else
      valid = parse_unsigned(value, std::numeric_limits<uint64_t>::max(), settings.seed);
    if (!valid)
      return usage_error("bad value for " + name + ": '" + value + "'");
  }

  if (repeatSecond && settings.dopplerHz != std::round(settings.dopplerHz))
    return usage_error("--repeat-second needs a whole number of Hz for --doppler-hz");

  std::string host;
  uint16_t port = 0;
  parse_address(address, host, port);

  SyntheticDevice device(settings, repeatSecond);
  iqstream::IqStreamServer server(device, host, port);
  iqstream::install_stop_signals(server);
  std::string error;
  if (!(connect ? server.connect(error) : server.listen(error)))
  {
    std::cerr << "retina-iq-standin: " << error << std::endl;
    return kExitCannotListen;
  }
  const std::string shownHost = host.find(':') == std::string::npos ? host : "[" + host + "]";
  std::cerr << "iq-standin: " << (connect ? "connecting to " : "listening on ") << shownHost
    << ":" << (connect ? port : server.port())
    << "; target at delay " << settings.delaySamples << " samples, Doppler "
    << settings.dopplerHz << " Hz, " << settings.targetDb << " dB; direct path "
    << settings.directDb << " dB; seed " << settings.seed << std::endl;
  if (stopOnStdinEof)
    iqstream::stop_on_stdin_eof(server);
  server.run();
  return 0;
}
