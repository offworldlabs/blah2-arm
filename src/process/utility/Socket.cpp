#include "Socket.h"
#include <iostream>

asio::io_context Socket::io_context;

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

bool Socket::sendData(const std::string& data) {
    // A connection dropped by an earlier failed send (for example, blah2-api
    // restarted) is reopened here, so data resumes once the API is back.
    if (!socket.is_open() && !reconnect()) {
        return false;
    }

    // One asio::write per frame: it loops until every byte is out or it fails,
    // so a short write can never splice a frame. Log once per outage.
    asio::error_code err;
    asio::write(socket, asio::buffer(data), err);

    if (err) {
        if (!failing) {
            std::cerr << "Error sending data to port " << endpoint.port()
                      << ": " << err.message() << std::endl;
        }
        failing = true;
        // The peer is gone: drop the connection and reconnect on a later frame.
        asio::error_code ignored;
        socket.close(ignored);
        return false;
    }
    if (failing) {
        std::cerr << "Sending to port " << endpoint.port() << " recovered"
                  << std::endl;
        failing = false;
    }
    return true;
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
