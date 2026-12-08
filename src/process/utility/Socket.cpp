#include "Socket.h"
#include <iostream>

asio::io_context Socket::io_context;
const uint32_t Socket::MTU = 1024;

Socket::Socket(const std::string& ip, uint16_t port)
    : endpoint(asio::ip::address::from_string(ip), port), socket(io_context) {
    try {
        socket.connect(endpoint);
    } catch (const std::exception& e) {
        std::cerr << "Error connecting to endpoint: " << e.what() << std::endl;
        throw;
    }
}

Socket::~Socket()
{
}

void Socket::sendData(const std::string& data) {
    // A connection dropped by an earlier failed send (for example, blah2-api
    // restarted) is reopened here, so data resumes once the API is back.
    if (!socket.is_open() && !reconnect()) {
        return;
    }

    asio::error_code err;

    for (std::size_t i = 0; i < (data.size() + MTU - 1) / MTU; ++i) {
        std::string subdata = data.substr(i * MTU, MTU);
        socket.write_some(asio::buffer(subdata, subdata.size()), err);

        if (err) {
            std::cerr << "Error sending data: " << err.message() << std::endl;
            // The peer is gone: drop the connection and reconnect on a later frame.
            asio::error_code ignored;
            socket.close(ignored);
            return;
        }
    }
}

bool Socket::reconnect() {
    const auto now = std::chrono::steady_clock::now();
    if (now - lastAttempt < std::chrono::seconds(1)) {
        return false;
    }
    lastAttempt = now;

    asio::error_code err;
    socket.connect(endpoint, err);
    if (err) {
        asio::error_code ignored;
        socket.close(ignored);
        return false;
    }
    std::cerr << "Reconnected to port " << endpoint.port() << std::endl;
    return true;
}
