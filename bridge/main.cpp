/// @file main.cpp
/// @brief retina-sdr-bridge: serves an SDRplay RSPduo to blah2 over the IQ
/// stream protocol (docs/iq-stream.md). JSON status lines go to stdout, logs
/// to stderr. Exit 0 after SIGTERM/SIGINT (Windows: a console control event)
/// or, with --stop-on-stdin-eof, when stdin closes; 1 if it cannot listen (or,
/// with --connect, has no numeric address to connect to), 2 on bad arguments.

#include "RspDuoDevice.h"

#include "capture/network/IqStreamServer.h"
#include "data/TuningLog.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <ostream>
#include <stdint.h>
#include <streambuf>
#include <string>
#include <unistd.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#endif

/// @brief RspDuo logs gain changes here; nothing reads them in the bridge.
TuningLog g_tuningLog;

namespace
{

constexpr const char *kDefaultListen = "127.0.0.1:30120";

/// @brief Writes to a file descriptor, a whole buffer per flush.
class FdStreamBuf : public std::streambuf
{
public:
  explicit FdStreamBuf(int _fd) : fd(_fd) { setp(buffer, buffer + sizeof(buffer)); }

protected:
  int_type overflow(int_type c) override
  {
    if (write_out() != 0)
      return traits_type::eof();
    if (!traits_type::eq_int_type(c, traits_type::eof()))
    {
      *pptr() = traits_type::to_char_type(c);
      pbump(1);
    }
    return traits_type::not_eof(c);
  }

  int sync() override { return write_out(); }

private:
  int write_out()
  {
    const char *p = pbase();
    size_t left = static_cast<size_t>(pptr() - pbase());
    setp(buffer, buffer + sizeof(buffer));
    while (left > 0)
    {
#ifdef _WIN32
      // left is at most sizeof(buffer).
      const int n = ::_write(fd, p, static_cast<unsigned int>(left));
#else
      const ssize_t n = ::write(fd, p, left);
#endif
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        return -1;
      p += n;
      left -= static_cast<size_t>(n);
    }
    return 0;
  }

  int fd;
  char buffer[4096];
};

void usage(std::ostream &out)
{
  out << "Usage: retina-sdr-bridge [--listen <host:port> | --connect <address:port>]\n"
         "                         [--stop-on-stdin-eof]\n"
         "Serves an SDRplay RSPduo to blah2 over the IQ stream protocol.\n"
         "  --listen <host:port>  address to listen on (default " << kDefaultListen << ")\n"
         "  --connect <address:port>\n"
         "                        connect to a blah2 that listens there (BLAH2_CAPTURE_LISTEN=true)\n"
         "                        instead of listening; a numeric address\n"
         "  --stop-on-stdin-eof   stop when stdin closes (for a parent without a console)\n"
         "  --help                show this help\n"
         "JSON status lines go to stdout, logs to stderr.\n";
}

/// @brief Split "host:port" or "[v6-address]:port".
bool parse_address(const std::string &text, std::string &host, uint16_t &port)
{
  std::string portText;
  if (!text.empty() && text[0] == '[')
  {
    const size_t close = text.find(']');
    if (close == std::string::npos || close + 1 >= text.size() || text[close + 1] != ':')
      return false;
    host = text.substr(1, close - 1);
    portText = text.substr(close + 2);
  }
  else
  {
    const size_t colon = text.rfind(':');
    if (colon == std::string::npos)
      return false;
    host = text.substr(0, colon);
    portText = text.substr(colon + 1);
    if (host.find(':') != std::string::npos)
      return false;
  }
  if (host.empty() || portText.empty() || portText.size() > 5
      || portText.find_first_not_of("0123456789") != std::string::npos)
    return false;
  const unsigned long value = std::stoul(portText);
  if (value > 65535)
    return false;
  port = static_cast<uint16_t>(value);
  return true;
}

void log_line(const std::string &line)
{
  std::cerr << "retina-sdr-bridge: " << line << std::endl;
}

#ifdef _WIN32
/// @brief Windows' counterpart of the POSIX descriptor juggling in main():
/// a descriptor of its own on the original stdout for the status lines, in
/// binary mode (lines end in "\n" only) and not inherited; then descriptor 1
/// and STD_OUTPUT_HANDLE go to stderr. SDRplay's library may bring its own C
/// runtime, which takes its stdout from STD_OUTPUT_HANDLE when the library
/// loads, so this has to run before the first client.
/// @return The status descriptor, or -1 if stdout cannot be duplicated (the
/// status lines then share stdout).
int keep_stdout_for_status()
{
  const int statusFd = ::_dup(1);
  if (statusFd < 0)
  {
    log_line(std::string("cannot keep other output off stdout: ") + std::strerror(errno));
    ::_setmode(1, _O_BINARY);
    return -1;
  }
  ::_setmode(statusFd, _O_BINARY);
  ::SetHandleInformation(reinterpret_cast<HANDLE>(::_get_osfhandle(statusFd)),
    HANDLE_FLAG_INHERIT, 0);
  if (::_dup2(2, 1) != 0 || !::SetStdHandle(STD_OUTPUT_HANDLE, ::GetStdHandle(STD_ERROR_HANDLE)))
    log_line("cannot keep other output off stdout: stderr cannot replace it");
  return statusFd;
}
#endif

} // namespace

int main(int argc, char **argv)
{
  std::string address;
  bool connect = false;
  bool stopOnStdinEof = false;
  for (int i = 1; i < argc; i++)
  {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h")
    {
      usage(std::cout);
      return 0;
    }
    const size_t equals = arg.find('=');
    const std::string name = arg.substr(0, equals);
    if ((name == "--listen" || name == "--connect") && address.empty()
        && (equals != std::string::npos || i + 1 < argc))
    {
      address = equals != std::string::npos ? arg.substr(equals + 1) : argv[++i];
      connect = name == "--connect";
      if (!address.empty())
        continue;
    }
    if (arg == "--stop-on-stdin-eof")
      stopOnStdinEof = true;
    else
    {
      std::cerr << "retina-sdr-bridge: bad argument: " << arg << "\n";
      usage(std::cerr);
      return 2;
    }
  }
  if (address.empty())
    address = kDefaultListen;
  std::string host;
  uint16_t port = 0;
  if (!parse_address(address, host, port))
  {
    std::cerr << "retina-sdr-bridge: bad address: " << address << "\n";
    usage(std::cerr);
    return 2;
  }

  // stdout carries only the status lines: they get their own descriptor, and
  // descriptor 1 goes to stderr for anything else that prints there (RspDuo's
  // error paths, SDRplay's library).
#ifdef _WIN32
  const int statusFd = keep_stdout_for_status();
#else
  const int statusFd = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
  if (statusFd < 0 || ::dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
    log_line(std::string("cannot keep other output off stdout: ") + std::strerror(errno));
#endif
  FdStreamBuf statusBuf(statusFd >= 0 ? statusFd : STDOUT_FILENO);
  std::ostream statusOut(&statusBuf);

  RspDuoDevice device;
  iqstream::IqStreamServer server(device, host, port, statusOut);
  iqstream::install_stop_signals(server);
  std::string error;
  if (!(connect ? server.connect(error) : server.listen(error)))
  {
    log_line(error);
    return 1;
  }
  log_line((connect ? "connecting to " : "listening on ") + address + (port == 0 ? " (port " + std::to_string(server.port()) + ")" : ""));
  if (stopOnStdinEof)
    iqstream::stop_on_stdin_eof(server);
  server.run();
  return 0;
}
