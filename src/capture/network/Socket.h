/// @file Socket.h
/// @brief The socket calls of the IQ stream server and client, on POSIX and
/// on Windows (Winsock 2.2). Declared without system headers, so the public
/// headers that hold a socket include it and stay free of windows.h.
/// @details POSIX makes the calls the server and client always made: fcntl
/// O_NONBLOCK and FD_CLOEXEC, SO_REUSEADDR, MSG_NOSIGNAL or SO_NOSIGPIPE,
/// poll(), errno, and a self-pipe to wake poll(). Windows starts Winsock
/// once per process, makes sockets non-blocking with ioctlsocket() and never
/// inherited by child processes, binds listen sockets with
/// SO_EXCLUSIVEADDRUSE, polls with WSAPoll(), reads errors with
/// WSAGetLastError(), and wakes poll() through a connected loopback TCP pair.
/// A program compiling Socket.cpp for Windows links ws2_32.

#ifndef CAPTURE_NETWORK_SOCKET_H
#define CAPTURE_NETWORK_SOCKET_H

#include <cstddef>
#include <stdint.h>
#include <string>

struct pollfd;

namespace iqstream::net
{

#ifdef _WIN32
/// @brief A Winsock SOCKET, which is a UINT_PTR.
using Handle = uintptr_t;
/// @brief INVALID_SOCKET.
inline constexpr Handle kInvalid = ~static_cast<Handle>(0);
#else
/// @brief A file descriptor.
using Handle = int;
inline constexpr Handle kInvalid = -1;
#endif

/// @brief socket(); on Windows WSASocketW(), not inheritable.
Handle open_socket(int family, int type, int protocol);

/// @brief close(); closesocket() on Windows. Also closes a wake channel end.
void close_socket(Handle socket);

/// @brief Non-blocking, closed on exec / not inherited, and never raising
/// SIGPIPE (SO_NOSIGPIPE where it exists). For every socket in use.
void set_socket_flags(Handle socket);

/// @brief Before bind() on a listen socket: SO_REUSEADDR; on Windows
/// SO_EXCLUSIVEADDRUSE, as its SO_REUSEADDR lets another process take the port.
void set_listen_options(Handle socket);

/// @brief send() of up to length bytes, never raising SIGPIPE. Windows sends
/// at most INT_MAX bytes a call, which callers see as a short send.
ptrdiff_t send_some(Handle socket, const void *data, size_t length);

/// @brief recv() of up to length bytes (Windows: up to INT_MAX).
ptrdiff_t recv_some(Handle socket, void *data, size_t length);

/// @brief shutdown() of the sending side.
void shutdown_send(Handle socket);

/// @brief poll(); WSAPoll() on Windows, given only the entries holding a
/// socket (an entry with kInvalid gets revents 0, as poll() treats -1).
int poll(::pollfd *fds, size_t count, int timeoutMs);

/// @brief The outcome of a non-blocking connect once poll() reports the
/// socket writable or failed: getsockopt(SO_ERROR), 0 if connected.
int connect_result(Handle socket);

/// @brief The error of the last failed call above on this thread: errno, or
/// WSAGetLastError().
int last_error();

/// @brief The call would have blocked: EAGAIN or EWOULDBLOCK; WSAEWOULDBLOCK.
bool would_block(int error);

/// @brief A signal interrupted the call: EINTR. Never on Windows.
bool interrupted(int error);

/// @brief connect() on a non-blocking socket is still going: EINPROGRESS or
/// EINTR; WSAEWOULDBLOCK on Windows.
bool connect_pending(int error);

/// @brief accept() found the connection already gone: ECONNABORTED;
/// WSAECONNRESET or WSAECONNABORTED on Windows.
bool accept_aborted(int error);

/// @brief Codes for an abandoned connect: ETIMEDOUT / ECANCELED, or their
/// Winsock counterparts, so error_text() reads them.
int timed_out_error();
int canceled_error();

/// @brief strerror(); on Windows the system's message (UTF-8, no line end).
std::string error_text(int error);

/// @brief gai_strerror() for a getaddrinfo() result; on Windows error_text().
std::string resolve_error_text(int code);

/// @brief Listen on host:port, with set_listen_options() and
/// set_socket_flags(): the first address host resolves to that can be bound.
/// @param error Set to the reason on failure.
/// @return The listening socket, or kInvalid.
Handle listen_on(const std::string &host, uint16_t port, std::string &error);

/// @brief The local port of a bound socket, 0 if unknown.
uint16_t local_port(Handle socket);

/// @brief True if address is a numeric IPv4 or IPv6 address.
/// @param error Set to the reason if not.
bool numeric_address(const std::string &address, std::string &error);

/// @brief Begin a non-blocking connect to a numeric address; host names are
/// refused. Once poll() reports the socket writable or failed,
/// connect_result() has the outcome.
/// @param error Set to the reason on failure.
/// @return The socket, or kInvalid.
Handle begin_connect(const std::string &address, uint16_t port, std::string &error);

/// @brief Make the wake channel: wake(pair[1]) makes pair[0] poll readable.
/// POSIX: pipe(), both ends non-blocking and close-on-exec. Windows: a
/// connected loopback TCP pair, both ends non-blocking and not inherited.
/// @param pair Set to {read end, write end}, or both kInvalid on failure.
/// @return 0, or the error (see error_text()).
int open_wake(Handle (&pair)[2]);

/// @brief Write one byte to the write end. Async-signal-safe on POSIX.
void wake(Handle writeEnd);

/// @brief Read what wake() wrote: read() / recv(), non-blocking.
ptrdiff_t wake_read(Handle readEnd, void *buffer, size_t size);

} // namespace iqstream::net

#endif
