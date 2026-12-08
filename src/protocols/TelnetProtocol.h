#pragma once

#include "TCPProtocol.h"

#include <deque>
#include <vector>

namespace tx {

// RFC 855-style option negotiation layered on top of a plain TCP socket.
// All negotiation bytes are consumed internally; only terminal payload is
// handed to readSome() callers.
class TelnetProtocol : public TCPProtocol {
public:
    bool connect(const SessionProfile& profile, std::string& err) override;
    int readSome(char* buf, size_t len, int timeoutMs) override;
    bool resize(int cols, int rows) override;
    std::string status() const override;

private:
    enum class ParseState {
        Data,
        Iac,
        Option,
        SubOption,
        SubOptionIac
    };

    void resetNegotiation();
    void feed(const char* data, size_t len);
    void handleOption(int command, int option);
    void sendNegotiation(int command, int option);
    void sendNAWS(int cols, int rows);
    int takeOutput(char* buf, size_t len);

    static bool supportedOption(int option);

    ParseState state_ = ParseState::Data;
    int pendingCommand_ = 0;
    std::vector<unsigned char> subBuffer_;
    std::deque<char> output_;

    // 0 = unknown, 1 = agreed/requested, 2 = refused.
    unsigned char peerDo_[256] = {};
    unsigned char ourWill_[256] = {};

    int cols_ = 80;
    int rows_ = 24;
};

} // namespace tx
