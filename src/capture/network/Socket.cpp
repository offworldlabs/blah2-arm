#include "Socket.h"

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

#include <algorithm>
#include <climits>
#include <type_traits>
#include <vector>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace iqstream::net
{

#ifdef _WIN32

static_assert(std::is_same_v<Handle, SOCKET>, "Handle must be SOCKET");
static_assert(kInvalid == INVALID_SOCKET, "kInvalid must be INVALID_SOCKET");

namespace
{

/// @brief WSAStartup(2.2), once per process: 0, or why it failed.
int startup()
{
  static const int result = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data);
  }();
  return result;
}

int clamp_length(size_t length)
{
  return static_cast<int>(std::min<size_t>(length, INT_MAX));
}

} // namespace

Handle open_socket(int family, int type, int protocol)
{
  const int started = startup();
  if (started != 0)
  {
    WSASetLastError(started);
    return kInvalid;
  }
  return WSASocketW(family, type, protocol, nullptr, 0,
    WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

void close_socket(Handle socket)
{
  ::closesocket(socket);
}

void set_socket_flags(Handle socket)
{
  u_long nonBlocking = 1;
  ::ioctlsocket(socket, FIONBIO, &nonBlocking);
  // Sockets accept() returns are made here, not by WSASocketW().
  ::SetHandleInformation(reinterpret_cast<HANDLE>(socket), HANDLE_FLAG_INHERIT, 0);
}

void set_listen_options(Handle socket)
{
  BOOL exclusive = TRUE;
  ::setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
    reinterpret_cast<const char *>(&exclusive), sizeof(exclusive));
}

ptrdiff_t send_some(Handle socket, const void *data, size_t length)
{
  return ::send(socket, static_cast<const char *>(data), clamp_length(length), 0);
}

ptrdiff_t recv_some(Handle socket, void *data, size_t length)
{
  return ::recv(socket, static_cast<char *>(data), clamp_length(length), 0);
}

void shutdown_send(Handle socket)
{
  ::shutdown(socket, SD_SEND);
}

int poll(::pollfd *fds, size_t count, int timeoutMs)
{
  // WSAPoll() fails with WSAEINVAL when no entry holds a socket, and not
  // every Windows (or Wine) ignores an entry holding INVALID_SOCKET: it sees
  // only the entries that hold one.
  constexpr size_t kOnStack = 16;
  ::pollfd stackEntries[kOnStack];
  size_t stackSlots[kOnStack];
  std::vector<::pollfd> heapEntries;
  std::vector<size_t> heapSlots;
  ::pollfd *entries = stackEntries;
  size_t *slots = stackSlots;
  if (count > kOnStack)
  {
    heapEntries.resize(count);
    heapSlots.resize(count);
    entries = heapEntries.data();
    slots = heapSlots.data();
  }
  ULONG used = 0;
  for (size_t i = 0; i < count; i++)
  {
    fds[i].revents = 0;
    if (fds[i].fd == INVALID_SOCKET)
      continue;
    entries[used] = fds[i];
    slots[used] = i;
    used++;
  }
  if (used == 0)
  {
    if (timeoutMs > 0)
      ::Sleep(static_cast<DWORD>(timeoutMs));
    return 0;
  }
  const int ready = ::WSAPoll(entries, used, timeoutMs);
  if (ready > 0)
  {
    for (ULONG k = 0; k < used; k++)
      fds[slots[k]].revents = entries[k].revents;
  }
  return ready;
}

int connect_result(Handle socket)
{
  int status = 0;
  int length = sizeof(status);
  if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&status), &length) != 0)
    return WSAGetLastError();
  return status;
}

int last_error()
{
  return WSAGetLastError();
}

bool would_block(int error)
{
  return error == WSAEWOULDBLOCK;
}

bool interrupted(int)
{
  return false;
}

bool connect_pending(int error)
{
  return error == WSAEWOULDBLOCK;
}

bool accept_aborted(int error)
{
  return error == WSAECONNRESET || error == WSAECONNABORTED;
}

int timed_out_error()
{
  return WSAETIMEDOUT;
}

int canceled_error()
{
  return WSAECANCELLED;
}

std::string error_text(int error)
{
  wchar_t text[512];
  const DWORD length = ::FormatMessageW(
    FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
    static_cast<DWORD>(error), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), text,
    sizeof(text) / sizeof(text[0]), nullptr);
  std::string out;
  if (length > 0)
  {
    const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length),
      nullptr, 0, nullptr, nullptr);
    if (bytes > 0)
    {
      out.resize(static_cast<size_t>(bytes));
      ::WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(), bytes,
        nullptr, nullptr);
    }
  }
  while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' '))
    out.pop_back();
  if (out.empty())
    out = "error " + std::to_string(error);
  return out;
}

std::string resolve_error_text(int code)
{
  // getaddrinfo() returns Winsock error codes.
  return error_text(code);
}

int open_wake(Handle (&pair)[2])
{
  pair[0] = pair[1] = kInvalid;
  const SOCKET listener = open_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET)
    return WSAGetLastError();
  SOCKET reader = INVALID_SOCKET;
  SOCKET writer = INVALID_SOCKET;
  int error = 0;
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int addressLength = sizeof(address);
  BOOL exclusive = TRUE;
  if (::setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
        reinterpret_cast<const char *>(&exclusive), sizeof(exclusive)) != 0
      || ::bind(listener, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0
      || ::listen(listener, 1) != 0
      || ::getsockname(listener, reinterpret_cast<sockaddr *>(&address), &addressLength) != 0
      || (writer = open_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) == INVALID_SOCKET
      || ::connect(writer, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0)
    error = WSAGetLastError();
  else
  {
    // Another local process may connect to the port first: take only the
    // connection that comes from our own end.
    sockaddr_in local{};
    int localLength = sizeof(local);
    if (::getsockname(writer, reinterpret_cast<sockaddr *>(&local), &localLength) != 0)
      error = WSAGetLastError();
    for (int attempt = 0; error == 0 && reader == INVALID_SOCKET && attempt < 8; attempt++)
    {
      sockaddr_in peer{};
      int peerLength = sizeof(peer);
      const SOCKET accepted = ::accept(listener, reinterpret_cast<sockaddr *>(&peer), &peerLength);
      if (accepted == INVALID_SOCKET)
        error = WSAGetLastError();
      else if (peer.sin_port == local.sin_port && peer.sin_addr.s_addr == local.sin_addr.s_addr)
        reader = accepted;
      else
        ::closesocket(accepted);
    }
    if (error == 0 && reader == INVALID_SOCKET)
      error = WSAECONNREFUSED;
  }
  ::closesocket(listener);
  if (error != 0)
  {
    if (writer != INVALID_SOCKET)
      ::closesocket(writer);
    WSASetLastError(error);
    return error;
  }
  set_socket_flags(reader);
  set_socket_flags(writer);
  // One byte per wake: never held back waiting for an ACK.
  BOOL noDelay = TRUE;
  ::setsockopt(writer, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&noDelay),
    sizeof(noDelay));
  pair[0] = reader;
  pair[1] = writer;
  return 0;
}

void wake(Handle writeEnd)
{
  const char byte = 1;
  ::send(writeEnd, &byte, 1, 0);
}

ptrdiff_t wake_read(Handle readEnd, void *buffer, size_t size)
{
  return recv_some(readEnd, buffer, size);
}

#else

namespace
{

// A peer that has gone away must never raise SIGPIPE: MSG_NOSIGNAL per send
// where it exists (Linux, recent macOS), SO_NOSIGPIPE per socket on macOS.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

void set_nonblocking_cloexec(int fd)
{
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
}

} // namespace

Handle open_socket(int family, int type, int protocol)
{
  return ::socket(family, type, protocol);
}

void close_socket(Handle socket)
{
  ::close(socket);
}

void set_socket_flags(Handle socket)
{
  set_nonblocking_cloexec(socket);
#ifdef SO_NOSIGPIPE
  int one = 1;
  setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

void set_listen_options(Handle socket)
{
  int one = 1;
  ::setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
}

ptrdiff_t send_some(Handle socket, const void *data, size_t length)
{
  return ::send(socket, data, length, kSendFlags);
}

ptrdiff_t recv_some(Handle socket, void *data, size_t length)
{
  return ::recv(socket, data, length, 0);
}

void shutdown_send(Handle socket)
{
  ::shutdown(socket, SHUT_WR);
}

int poll(::pollfd *fds, size_t count, int timeoutMs)
{
  return ::poll(fds, static_cast<nfds_t>(count), timeoutMs);
}

int connect_result(Handle socket)
{
  int status = 0;
  socklen_t length = sizeof(status);
  if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, &status, &length) != 0)
    return errno;
  return status;
}

int last_error()
{
  return errno;
}

bool would_block(int error)
{
  return error == EAGAIN || error == EWOULDBLOCK;
}

bool interrupted(int error)
{
  return error == EINTR;
}

bool connect_pending(int error)
{
  return error == EINPROGRESS || error == EINTR;
}

bool accept_aborted(int error)
{
  return error == ECONNABORTED;
}

int timed_out_error()
{
  return ETIMEDOUT;
}

int canceled_error()
{
  return ECANCELED;
}

std::string error_text(int error)
{
  return std::strerror(error);
}

std::string resolve_error_text(int code)
{
  return ::gai_strerror(code);
}

int open_wake(Handle (&pair)[2])
{
  if (::pipe(pair) != 0)
  {
    const int error = errno;
    pair[0] = pair[1] = kInvalid;
    return error;
  }
  for (const int fd : pair)
    set_nonblocking_cloexec(fd);
  return 0;
}

void wake(Handle writeEnd)
{
  const char byte = 1;
  const ssize_t written = ::write(writeEnd, &byte, 1);
  (void)written;
}

ptrdiff_t wake_read(Handle readEnd, void *buffer, size_t size)
{
  return ::read(readEnd, buffer, size);
}

#endif

namespace
{

/// @brief getaddrinfo() for a TCP port; free the result with freeaddrinfo().
/// @return The addresses, or nullptr with error set.
addrinfo *resolve(const std::string &host, uint16_t port, int flags, std::string &error)
{
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICSERV | flags;
#ifdef _WIN32
  startup();
#endif
  addrinfo *result = nullptr;
  const int rc = ::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &result);
  if (rc == 0)
    return result;
  error = "cannot resolve " + host + ": " + resolve_error_text(rc);
  return nullptr;
}

} // namespace

Handle listen_on(const std::string &host, uint16_t port, std::string &error)
{
  addrinfo *addresses = resolve(host, port, 0, error);
  if (addresses == nullptr)
    return kInvalid;
  Handle listening = kInvalid;
  std::string lastError = "no address";
  for (addrinfo *ai = addresses; ai != nullptr && listening == kInvalid; ai = ai->ai_next)
  {
    const Handle fd = open_socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd == kInvalid)
    {
      lastError = error_text(last_error());
      continue;
    }
    set_listen_options(fd);
    if (::bind(fd, ai->ai_addr, ai->ai_addrlen) != 0 || ::listen(fd, 8) != 0)
    {
      lastError = error_text(last_error());
      close_socket(fd);
      continue;
    }
    set_socket_flags(fd);
    listening = fd;
  }
  ::freeaddrinfo(addresses);
  if (listening == kInvalid)
    error = "cannot listen on " + host + ":" + std::to_string(port) + ": " + lastError;
  return listening;
}

uint16_t local_port(Handle socket)
{
  sockaddr_storage bound{};
  socklen_t length = sizeof(bound);
  if (::getsockname(socket, reinterpret_cast<sockaddr *>(&bound), &length) != 0)
    return 0;
  if (bound.ss_family == AF_INET)
    return ntohs(reinterpret_cast<sockaddr_in *>(&bound)->sin_port);
  if (bound.ss_family == AF_INET6)
    return ntohs(reinterpret_cast<sockaddr_in6 *>(&bound)->sin6_port);
  return 0;
}

bool numeric_address(const std::string &address, std::string &error)
{
  addrinfo *target = resolve(address, 1, AI_NUMERICHOST, error);
  if (target == nullptr)
    return false;
  ::freeaddrinfo(target);
  return true;
}

Handle begin_connect(const std::string &address, uint16_t port, std::string &error)
{
  addrinfo *target = resolve(address, port, AI_NUMERICHOST, error);
  if (target == nullptr)
    return kInvalid;
  Handle fd = open_socket(target->ai_family, target->ai_socktype, target->ai_protocol);
  int failure = fd == kInvalid ? last_error() : 0;
  if (fd != kInvalid)
  {
    set_socket_flags(fd);
    if (::connect(fd, target->ai_addr, target->ai_addrlen) != 0)
      failure = last_error();
  }
  ::freeaddrinfo(target);
  if (failure == 0 || (fd != kInvalid && connect_pending(failure)))
    return fd;
  error = error_text(failure);
  if (fd != kInvalid)
    close_socket(fd);
  return kInvalid;
}

} // namespace iqstream::net
