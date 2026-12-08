// When the API restarts, every blah2 data connection is reset. Socket must
// notice, drop the dead connection, and reopen it once the API listens again,
// or the radar runs on with nowhere to send its data.

#include "process/utility/Socket.h"

#include <asio.hpp>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

static int failures = 0;

static void require(bool condition, const char* message)
{
  std::printf("%-62s %s\n", message, condition ? "ok" : "FAIL");
  if (!condition) failures++;
}

int main()
{
  asio::io_context ctx;
  asio::ip::tcp::acceptor acceptor(ctx,
    asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
  const uint16_t port = acceptor.local_endpoint().port();

  Socket socket("127.0.0.1", port);

  // First connection: accept it, then drop it, as a restarting API does.
  {
    asio::ip::tcp::socket first(ctx);
    acceptor.accept(first);
    first.close();
  }

  // The second connection is what a restarted API would accept. Read one
  // frame from it in the background.
  std::string received;
  std::thread listener([&] {
    asio::ip::tcp::socket second(ctx);
    acceptor.accept(second);
    char buf[256];
    asio::error_code err;
    while (received.find('}') == std::string::npos)
    {
      std::size_t n = second.read_some(asio::buffer(buf), err);
      if (err) break;
      received.append(buf, n);
    }
  });

  // Keep sending at the radar's 2 Hz-ish cadence, faster here, until a frame
  // arrives on the new connection or 5 s pass.
  const std::string frame = "{\"frame\":1}";
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  bool threw = false;
  while (received.empty() && std::chrono::steady_clock::now() < deadline)
  {
    try { socket.sendData(frame); } catch (...) { threw = true; }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  // Unblock the listener if nothing came, so the test can report.
  if (received.empty()) { asio::error_code ignored; acceptor.close(ignored); }
  listener.join();

  require(!threw, "sending across a dropped connection does not throw");
  require(received.find(frame) != std::string::npos,
          "a frame arrives on the reopened connection");

  std::printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
