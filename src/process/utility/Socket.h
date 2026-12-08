/// @file Socket.h
/// @class Socket
/// @brief A class to implement network socket functionality.
/// @details Used to pass radar data from app to the API.
/// @author 30hours

#ifndef SOCKET_H
#define SOCKET_H

#include <string>
#include <cstdint>
#include <asio.hpp>
#include <chrono>

class Socket 
{
private:
    /// @brief Common io_context for all socket objects.
    static asio::io_context io_context;

    /// @brief Common MTU size for all socket objects.
    static const uint32_t MTU;

    /// @brief The ASIO endpoint.
    asio::ip::tcp::endpoint endpoint;

    /// @brief The ASIO socket.
    asio::ip::tcp::socket socket;

    /// @brief When the last reconnect was attempted, to try at most once a second.
    std::chrono::steady_clock::time_point lastAttempt{};

    /// @brief Reopen a dropped connection, at most once a second.
    /// @return True if the socket is connected afterwards.
    bool reconnect();

public:
    /// @brief Constructor for Socket.
    /// @param ip IP address of data destination.
    /// @param port Port of data destination.
    /// @return The object.
    Socket(const std::string& ip, uint16_t port);

    /// @brief Destructor.
    /// @return Void.
    ~Socket();

    /// @brief Helper function to send data in chunks.
    /// @param data String of complete data to send.
    /// @return Void.
    void sendData(const std::string& data);

};

#endif
