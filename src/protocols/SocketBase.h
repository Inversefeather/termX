#pragma once

#include "../core/Types.h"

#include <atomic>
#include <string>

#include <winsock2.h>
#include <ws2tcpip.h>

namespace tx {

// Thin Winsock wrapper shared by TCPProtocol and SSHProtocol.
// It owns exactly one SOCKET and provides connection / timed IO helpers.
class SocketBase : public Protocol {
public:
    SocketBase() = default;
    ~SocketBase() override { close(); }

    // Process-wide WSAStartup, safe to call any number of times.
    static bool ensureWSA(std::string& err);

    // Protocol implementation (connect stays pure virtual for subclasses).
    void close() override;
    bool isOpen() const override;
    int readSome(char* buf, size_t len, int timeoutMs) override;
    bool writeAll(const char* data, size_t len) override;
    bool resize(int cols, int rows) override;
    std::string status() const override;

protected:
    // Resolve host (IPv4 / IPv6 / name) and connect with a bounded timeout.
    bool connectTo(const std::string& host, uint16_t port, int timeoutMs, std::string& err);

    void setNonBlocking(bool nonBlocking);
    void closeSocket(); // raw close, does not touch closed_ (used by subclasses)

    SOCKET socket() const { return sock_; }

    std::string host_;
    uint16_t port_ = 0;
    SOCKET sock_ = INVALID_SOCKET;
    std::atomic<bool> closed_{true};
};

} // namespace tx
