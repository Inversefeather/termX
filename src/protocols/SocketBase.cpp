#include "SocketBase.h"

#include <algorithm>
#include <chrono>
#include <mutex>

namespace tx {

namespace {

std::once_flag g_wsaOnce;
int g_wsaResult = 0;

bool initWSA(std::string& err)
{
    std::call_once(g_wsaOnce, []() {
        WSADATA data;
        g_wsaResult = ::WSAStartup(MAKEWORD(2, 2), &data);
    });
    if (g_wsaResult != 0) {
        err = "WSAStartup failed with code " + std::to_string(g_wsaResult);
        return false;
    }
    return true;
}

timeval makeTimeval(int timeoutMs)
{
    timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = static_cast<long>((timeoutMs % 1000) * 1000);
    return tv;
}

} // namespace

bool SocketBase::ensureWSA(std::string& err)
{
    return initWSA(err);
}

bool SocketBase::connectTo(const std::string& host, uint16_t port, int timeoutMs, std::string& err)
{
    close();
    if (!initWSA(err))
        return false;

    const std::string service = std::to_string(port);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* result = nullptr;
    const char* node = host.empty() ? "127.0.0.1" : host.c_str();
    const int rc = ::getaddrinfo(node, service.c_str(), &hints, &result);
    if (rc != 0 || result == nullptr) {
        if (result != nullptr)
            ::freeaddrinfo(result);
        err = "getaddrinfo('" + host + "') failed with code " + std::to_string(rc);
        return false;
    }

    bool connected = false;
    std::string lastErr = "connect failed";
    const int cappedTimeout = std::max(1, timeoutMs);

    for (addrinfo* ai = result; ai != nullptr; ai = ai->ai_next) {
        SOCKET candidate = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (candidate == INVALID_SOCKET) {
            lastErr = "socket failed: " + std::to_string(::WSAGetLastError());
            continue;
        }

        u_long nonBlocking = 1;
        ::ioctlsocket(candidate, FIONBIO, &nonBlocking);

        if (::connect(candidate, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
            connected = true;
        } else {
            const int connectErr = ::WSAGetLastError();
            if (connectErr == WSAEWOULDBLOCK || connectErr == WSAEINPROGRESS) {
                fd_set writeSet, exceptSet;
                FD_ZERO(&writeSet);
                FD_ZERO(&exceptSet);
                FD_SET(candidate, &writeSet);
                FD_SET(candidate, &exceptSet);

                timeval tv = makeTimeval(cappedTimeout);
                const int selected = ::select(0, nullptr, &writeSet, &exceptSet, &tv);
                if (selected > 0) {
                    int socketError = 0;
                    int optLen = static_cast<int>(sizeof(socketError));
                    if (::getsockopt(candidate, SOL_SOCKET, SO_ERROR,
                                     reinterpret_cast<char*>(&socketError), &optLen) == 0 &&
                        socketError == 0) {
                        connected = true;
                    } else {
                        lastErr = "connect failed: " + std::to_string(socketError);
                    }
                } else if (selected == 0) {
                    lastErr = "connect timed out";
                } else {
                    lastErr = "select failed: " + std::to_string(::WSAGetLastError());
                }
            } else {
                lastErr = "connect failed: " + std::to_string(connectErr);
            }
        }

        if (connected) {
            sock_ = candidate;
            break;
        }
        ::closesocket(candidate);
    }

    ::freeaddrinfo(result);

    if (!connected) {
        err = lastErr;
        return false;
    }

    setNonBlocking(false);
    host_ = host;
    port_ = port;
    closed_.store(false);
    return true;
}

void SocketBase::setNonBlocking(bool nonBlocking)
{
    if (sock_ == INVALID_SOCKET)
        return;
    u_long mode = nonBlocking ? 1UL : 0UL;
    ::ioctlsocket(sock_, FIONBIO, &mode);
}

void SocketBase::closeSocket()
{
    if (sock_ != INVALID_SOCKET) {
        ::closesocket(sock_);
        sock_ = INVALID_SOCKET;
    }
}

void SocketBase::close()
{
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true))
        return;
    closeSocket();
}

bool SocketBase::isOpen() const
{
    return !closed_.load() && sock_ != INVALID_SOCKET;
}

int SocketBase::readSome(char* buf, size_t len, int timeoutMs)
{
    if (len == 0)
        return 0;
    if (closed_.load() || sock_ == INVALID_SOCKET)
        return -1;

    fd_set readSet, exceptSet;
    FD_ZERO(&readSet);
    FD_ZERO(&exceptSet);
    FD_SET(sock_, &readSet);
    FD_SET(sock_, &exceptSet);

    timeval tv = makeTimeval(std::max(0, timeoutMs));
    const int selected = ::select(0, &readSet, nullptr, &exceptSet, &tv);
    if (selected == 0)
        return 0;
    if (selected < 0) {
        close();
        return -1;
    }

    const int wanted = static_cast<int>(std::min<size_t>(len, 64u * 1024u));
    const int received = ::recv(sock_, buf, wanted, 0);
    if (received > 0)
        return received;
    if (received == 0) {
        close();
        return -1;
    }

    const int error = ::WSAGetLastError();
    if (error == WSAEWOULDBLOCK)
        return 0;

    close();
    return -1;
}

bool SocketBase::writeAll(const char* data, size_t len)
{
    if (closed_.load() || sock_ == INVALID_SOCKET)
        return false;

    size_t left = len;
    const char* cursor = data;
    while (left > 0) {
        const int chunk = static_cast<int>(std::min<size_t>(left, 64u * 1024u));
        const int sent = ::send(sock_, cursor, chunk, 0);
        if (sent > 0) {
            cursor += sent;
            left -= static_cast<size_t>(sent);
            continue;
        }
        const int error = ::WSAGetLastError();
        if (sent == 0 || error != WSAEWOULDBLOCK) {
            close();
            return false;
        }
        ::Sleep(1);
    }
    return true;
}

bool SocketBase::resize(int, int)
{
    // Plain TCP has no terminal size concept.
    return true;
}

std::string SocketBase::status() const
{
    if (!isOpen())
        return "Not connected";
    return host_ + ":" + std::to_string(port_) + " (connected)";
}

} // namespace tx
