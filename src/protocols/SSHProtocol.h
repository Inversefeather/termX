#pragma once

#include "SocketBase.h"

#include <libssh2.h>

namespace tx {

// libssh2-backed SSH transport. The socket is owned by SocketBase; all
// libssh2 objects are released in close() / the destructor.
class SSHProtocol : public SocketBase {
public:
    ~SSHProtocol() override { close(); }

    bool connect(const SessionProfile& profile, std::string& err) override;
    void close() override;
    int readSome(char* buf, size_t len, int timeoutMs) override;
    bool writeAll(const char* data, size_t len) override;
    bool resize(int cols, int rows) override;
    std::string status() const override;

private:
    int waitSocket(int timeoutMs);

    template <typename Fn>
    bool retryUntil(Fn fn, int timeoutMs);

    LIBSSH2_SESSION* session_ = nullptr;
    LIBSSH2_CHANNEL* channel_ = nullptr;

    int cols_ = 80;
    int rows_ = 24;
    std::string authInfo_;
};

} // namespace tx
