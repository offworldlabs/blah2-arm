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
        return false;
    }
    if (failing) {
        std::cerr << "Sending to port " << endpoint.port() << " recovered"
                  << std::endl;
        failing = false;
    }
    return true;
}
