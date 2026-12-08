// Socket::sendData must deliver a whole frame byte for byte, however large,
// and must report a dead peer without throwing. The frames it carries are JSON
// documents of up to a few MB (the delay-Doppler map), so a lost or reordered
// byte corrupts the document silently.

#include "process/utility/Socket.h"

#include <asio.hpp>
#include <cstdio>
#include <string>
#include <thread>

static int failures = 0;

static void require(bool condition, const char* message)
{
  std::printf("%-62s %s\n", message, condition ? "ok" : "FAIL");
  if (!condition) failures++;
}

// A frame of the map's size with every byte position distinguishable.
static std::string make_frame(std::size_t n)
{
  std::string s(n, '\0');
  for (std::size_t i = 0; i < n; i++) s[i] = char('!' + (i * 7919) % 90);
  return s;
}

int main()
{
  asio::io_context ctx;
  asio::ip::tcp::acceptor acceptor(ctx,
    asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
  const uint16_t port = acceptor.local_endpoint().port();

  const std::string frame = make_frame(3'000'017);
  std::string received;

  // The receiver reads slowly in small pieces, so the sender's kernel buffer
  // fills and its writes cannot all complete in one call.
  std::thread receiver([&] {
    asio::ip::tcp::socket peer(ctx);
    acceptor.accept(peer);
    char buf[700];
    asio::error_code err;
    while (received.size() < 2 * frame.size())
    {
      std::size_t n = peer.read_some(asio::buffer(buf), err);
      if (err) break;
      received.append(buf, n);
      if (received.size() % 97 == 0) std::this_thread::yield();
    }
    peer.close();
  });

  {
    Socket socket("127.0.0.1", port);
    require(socket.sendData(frame), "first 3 MB frame reports success");
    require(socket.sendData(frame), "second 3 MB frame reports success");
    receiver.join();
    require(received.size() == 2 * frame.size(), "every byte of both frames arrived");
    require(received == frame + frame, "bytes arrive intact and in order");

    // The peer has closed. The first send after that can still land in the
    // kernel buffer; a later one must fail, and none may throw.
    bool failed = false;
    try
    {
      for (int i = 0; i < 50 && !failed; i++)
      {
        failed = !socket.sendData(frame);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      require(true, "sending to a closed peer does not throw");
    }
    catch (...)
    {
      require(false, "sending to a closed peer does not throw");
    }
    require(failed, "sending to a closed peer reports failure");
  }

  std::printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
