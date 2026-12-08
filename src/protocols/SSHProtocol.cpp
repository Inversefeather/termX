#include "SSHProtocol.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace tx {

namespace {

std::once_flag g_libssh2Once;

void initLibssh2()
{
    // Intentionally never calls libssh2_exit(): that is a process-wide
    // teardown and must not happen when a single connection closes.
    std::call_once(g_libssh2Once, []() { libssh2_init(0); });
}

// This libssh2 build's keyboard-interactive API has no abstract/user-data
// parameter, so the password is passed through thread-local storage. The
// callback is invoked synchronously by libssh2 on the authenticating thread.
thread_local std::string t_keyboardPassword;

void keyboardInteractiveCallback(const char*, int,
                                 const char*, int,
                                 int numPrompts,
                                 const LIBSSH2_USERAUTH_KBDINT_PROMPT*,
                                 LIBSSH2_USERAUTH_KBDINT_RESPONSE* responses,
                                 void**)
{
    const char* password = t_keyboardPassword.c_str();
    const size_t length = std::strlen(password);

    for (int i = 0; i < numPrompts; ++i) {
        char* text = static_cast<char*>(std::malloc(length + 1));
        if (text != nullptr) {
            std::memcpy(text, password, length + 1);
            responses[i].text = text;
            responses[i].length = static_cast<unsigned int>(length);
        } else {
            responses[i].text = nullptr;
            responses[i].length = 0;
        }
    }
}

timeval makeSshTimeval(int timeoutMs)
{
    timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = static_cast<long>((timeoutMs % 1000) * 1000);
    return tv;
}

} // namespace

int SSHProtocol::waitSocket(int timeoutMs)
{
    if (sock_ == INVALID_SOCKET)
        return -1;

    fd_set readSet, writeSet, exceptSet;
    FD_ZERO(&readSet);
    FD_ZERO(&writeSet);
    FD_ZERO(&exceptSet);
    FD_SET(sock_, &readSet);
    FD_SET(sock_, &writeSet);
    FD_SET(sock_, &exceptSet);

    timeval tv = makeSshTimeval(std::max(0, timeoutMs));
    const int selected = ::select(0, &readSet, &writeSet, &exceptSet, &tv);
    if (selected > 0)
        return 1;
    if (selected == 0)
        return 0;
    return -1;
}

template <typename Fn>
bool SSHProtocol::retryUntil(Fn fn, int timeoutMs)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1, timeoutMs));
    for (;;) {
        const int rc = fn();
        if (rc != LIBSSH2_ERROR_EAGAIN)
            return rc >= 0;

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return false;
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remaining <= 0)
            return false;

        if (waitSocket(std::min(remaining, 200)) < 0)
            return false;
        // libssh2 may have decrypted data buffered without the socket being
        // readable, so always loop back into fn() even after a wait timeout.
    }
}

bool SSHProtocol::connect(const SessionProfile& profile, std::string& err)
{
    close();
    initLibssh2();

    const uint16_t port = profile.port == 0 ? 22 : profile.port;
    if (!connectTo(profile.host, port, 8000, err))
        return false;

    setNonBlocking(true);

    session_ = libssh2_session_init_ex(nullptr, nullptr, nullptr, nullptr);
    if (session_ == nullptr) {
        err = "libssh2_session_init_ex failed";
        close();
        return false;
    }
    libssh2_session_set_blocking(session_, 0);

    const auto libSock = static_cast<libssh2_socket_t>(sock_);
    if (!retryUntil([&]() { return libssh2_session_handshake(session_, libSock); }, 15000)) {
        err = "SSH handshake failed";
        close();
        return false;
    }

    const std::string user = profile.username.empty() ? std::string("anonymous")
                                                       : profile.username;
    bool authenticated = false;
    std::string method;

    if (!profile.privateKeyPath.empty()) {
        const char* passphrase = profile.privateKeyPassphrase.empty()
                                     ? nullptr
                                     : profile.privateKeyPassphrase.c_str();
        if (retryUntil([&]() {
                return libssh2_userauth_publickey_fromfile_ex(
                    session_, user.c_str(), user.size(),
                    profile.privateKeyPath.c_str(),
                    profile.privateKeyPath.c_str(),
                    passphrase);
            }, 15000)) {
            authenticated = true;
            method = "publickey";
        }
    }

    if (!authenticated && !profile.password.empty()) {
        if (retryUntil([&]() {
                return libssh2_userauth_password_ex(session_, user.c_str(), user.size(),
                                                    profile.password.c_str(),
                                                    profile.password.size(), nullptr);
            }, 15000)) {
            authenticated = true;
            method = "password";
        }
    }

    if (!authenticated) {
        t_keyboardPassword = profile.password;
        if (retryUntil([&]() {
                return libssh2_userauth_keyboard_interactive_ex(
                    session_, user.c_str(), static_cast<unsigned int>(user.size()),
                    &keyboardInteractiveCallback);
            }, 15000)) {
            authenticated = true;
            method = "keyboard-interactive";
        }
        t_keyboardPassword.clear();
    }

    if (!authenticated && !libssh2_userauth_authenticated(session_)) {
        err = "SSH authentication failed";
        close();
        return false;
    }
    if (method.empty())
        method = "none";

    if (!retryUntil([&]() -> int {
            channel_ = libssh2_channel_open_session(session_);
            if (channel_ != nullptr)
                return 0;
            const int lastError = libssh2_session_last_errno(session_);
            return lastError == 0 ? LIBSSH2_ERROR_EAGAIN : lastError;
        }, 10000)) {
        err = "libssh2_channel_open_session failed";
        close();
        return false;
    }

    const char* term = "xterm-256color";
    if (!retryUntil([&]() {
            return libssh2_channel_request_pty_ex(channel_, term,
                                                  std::strlen(term), nullptr, 0,
                                                  cols_, rows_, 0, 0);
        }, 10000)) {
        err = "libssh2_channel_request_pty failed";
        close();
        return false;
    }

    int startResult = 0;
    if (!profile.initialCommand.empty()) {
        startResult = retryUntil([&]() {
            return libssh2_channel_exec(channel_, profile.initialCommand.c_str());
        }, 10000);
    } else {
        startResult = retryUntil([&]() {
            return libssh2_channel_shell(channel_);
        }, 10000);
    }
    if (!startResult) {
        err = "failed to start remote shell/command";
        close();
        return false;
    }

    authInfo_ = method;
    return true;
}

void SSHProtocol::close()
{
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true))
        return;

    if (channel_ != nullptr) {
        libssh2_channel_close(channel_);
        libssh2_channel_free(channel_);
        channel_ = nullptr;
    }
    if (session_ != nullptr) {
        libssh2_session_disconnect(session_, "TermX: disconnect");
        libssh2_session_free(session_);
        session_ = nullptr;
    }
    closeSocket();
}

int SSHProtocol::readSome(char* buf, size_t len, int timeoutMs)
{
    if (len == 0)
        return 0;
    if (!isOpen() || channel_ == nullptr)
        return -1;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeoutMs));
    auto lastKeepalive = std::chrono::steady_clock::now();

    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now - lastKeepalive >= std::chrono::seconds(10)) {
            int bytes = 0;
            static_cast<void>(libssh2_keepalive_send(session_, &bytes));
            lastKeepalive = now;
        }

        const size_t wanted = std::min<size_t>(len, 64u * 1024u);
        const ssize_t received = libssh2_channel_read_ex(channel_, 0, buf, wanted);
        if (received > 0)
            return static_cast<int>(received);
        if (received == 0) {
            close();
            return -1; // remote closed the channel
        }
        if (received == LIBSSH2_ERROR_EAGAIN) {
            const auto current = std::chrono::steady_clock::now();
            if (current >= deadline)
                return 0;
            const int remaining = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - current).count());
            waitSocket(std::min(remaining, 20));
            continue;
        }

        close();
        return -1;
    }
}

bool SSHProtocol::writeAll(const char* data, size_t len)
{
    if (!isOpen() || channel_ == nullptr)
        return false;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    size_t left = len;
    const char* cursor = data;

    while (left > 0) {
        const size_t chunk = std::min<size_t>(left, 32u * 1024u);
        const ssize_t sent = libssh2_channel_write_ex(channel_, 0, cursor, chunk);
        if (sent > 0) {
            cursor += sent;
            left -= static_cast<size_t>(sent);
            continue;
        }
        if (sent == LIBSSH2_ERROR_EAGAIN) {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            waitSocket(1);
            ::Sleep(1);
            continue;
        }
        return false;
    }
    return true;
}

bool SSHProtocol::resize(int cols, int rows)
{
    if (cols > 0 && rows > 0) {
        cols_ = cols;
        rows_ = rows;
    }
    if (channel_ == nullptr)
        return false;
    return retryUntil([&]() {
        return libssh2_channel_request_pty_size_ex(channel_, cols_, rows_, 0, 0);
    }, 5000);
}

std::string SSHProtocol::status() const
{
    if (!isOpen())
        return "SSH: not connected";
    return "SSH " + host_ + ":" + std::to_string(port_) +
           " [" + authInfo_ + "] (host key not verified)";
}

} // namespace tx
