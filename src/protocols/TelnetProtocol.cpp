#include "TelnetProtocol.h"

#include <algorithm>
#include <chrono>

namespace tx {

namespace {

constexpr unsigned char kIac = 255;
constexpr unsigned char kDont = 254;
constexpr unsigned char kDo = 252;
constexpr unsigned char kWont = 253;
constexpr unsigned char kWill = 251;
constexpr unsigned char kSb = 250;
constexpr unsigned char kSe = 240;

constexpr unsigned char kOptEcho = 1;
constexpr unsigned char kOptSga = 3;
constexpr unsigned char kOptTtype = 24;
constexpr unsigned char kOptNaws = 31;
constexpr unsigned char kOptLinemode = 34;
constexpr unsigned char kOptCharset = 42;
constexpr unsigned char kTtypeSend = 1;

} // namespace

bool TelnetProtocol::supportedOption(int option)
{
    switch (option) {
    case kOptEcho:
    case kOptSga:
    case kOptTtype:
    case kOptNaws:
    case kOptLinemode:
    case kOptCharset:
        return true;
    default:
        return false;
    }
}

void TelnetProtocol::resetNegotiation()
{
    state_ = ParseState::Data;
    pendingCommand_ = 0;
    subBuffer_.clear();
    output_.clear();
    for (int i = 0; i < 256; ++i) {
        peerDo_[i] = 0;
        ourWill_[i] = 0;
    }
}

void TelnetProtocol::sendNegotiation(int command, int option)
{
    if (option < 0 || option > 255)
        return;

    switch (command) {
    case kDo:   peerDo_[option] = 1; break;
    case kDont: peerDo_[option] = 2; break;
    case kWill: ourWill_[option] = 1; break;
    case kWont: ourWill_[option] = 2; break;
    default: return;
    }

    const unsigned char message[3] = {
        kIac, static_cast<unsigned char>(command), static_cast<unsigned char>(option)
    };
    SocketBase::writeAll(reinterpret_cast<const char*>(message), sizeof(message));
}

void TelnetProtocol::handleOption(int command, int option)
{
    if (option < 0 || option > 255)
        return;

    switch (command) {
    case kWill:
        if (peerDo_[option] == 0) {
            if (supportedOption(option))
                sendNegotiation(kDo, option);
            else
                sendNegotiation(kDont, option);
        }
        break;
    case kDo:
        if (ourWill_[option] == 0) {
            if (supportedOption(option))
                sendNegotiation(kWill, option);
            else
                sendNegotiation(kWont, option);
        }
        break;
    case kWont:
        if (peerDo_[option] != 2)
            sendNegotiation(kDont, option);
        break;
    case kDont:
        if (ourWill_[option] != 2)
            sendNegotiation(kWont, option);
        break;
    default:
        break;
    }
}

void TelnetProtocol::sendNAWS(int cols, int rows)
{
    const unsigned int width = static_cast<unsigned int>(std::max(0, std::min(cols, 65535)));
    const unsigned int height = static_cast<unsigned int>(std::max(0, std::min(rows, 65535)));

    const unsigned char message[9] = {
        kIac, kSb, kOptNaws,
        static_cast<unsigned char>((width >> 8) & 0xff),
        static_cast<unsigned char>(width & 0xff),
        static_cast<unsigned char>((height >> 8) & 0xff),
        static_cast<unsigned char>(height & 0xff),
        kIac, kSe
    };
    SocketBase::writeAll(reinterpret_cast<const char*>(message), sizeof(message));
}

void TelnetProtocol::feed(const char* data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        switch (state_) {
        case ParseState::Data:
            if (c == kIac)
                state_ = ParseState::Iac;
            else
                output_.push_back(static_cast<char>(c));
            break;

        case ParseState::Iac:
            if (c == kIac) {
                output_.push_back(static_cast<char>(kIac));
                state_ = ParseState::Data;
            } else if (c == kWill || c == kWont || c == kDo || c == kDont) {
                pendingCommand_ = c;
                state_ = ParseState::Option;
            } else if (c == kSb) {
                subBuffer_.clear();
                state_ = ParseState::SubOption;
            } else {
                // NOP / SE / GA / other one-byte commands: ignored.
                state_ = ParseState::Data;
            }
            break;

        case ParseState::Option:
            handleOption(pendingCommand_, c);
            state_ = ParseState::Data;
            break;

        case ParseState::SubOption:
            if (c == kIac)
                state_ = ParseState::SubOptionIac;
            else
                subBuffer_.push_back(c);
            break;

        case ParseState::SubOptionIac:
            if (c == kIac) {
                subBuffer_.push_back(kIac);
                state_ = ParseState::SubOption;
            } else if (c == kSe) {
                if (subBuffer_.size() >= 2 &&
                    subBuffer_[0] == kOptTtype &&
                    subBuffer_[1] == kTtypeSend) {
                    const std::string terminal = "XTERM-256COLOR";
                    std::vector<unsigned char> reply;
                    reply.reserve(5 + terminal.size());
                    reply.push_back(kIac);
                    reply.push_back(kSb);
                    reply.push_back(kOptTtype);
                    for (char ch : terminal)
                        reply.push_back(static_cast<unsigned char>(ch));
                    reply.push_back(kIac);
                    reply.push_back(kSe);
                    SocketBase::writeAll(reinterpret_cast<const char*>(reply.data()),
                                         reply.size());
                }
                subBuffer_.clear();
                state_ = ParseState::Data;
            } else {
                // IAC followed by something other than IAC/SE inside SB:
                // keep both bytes as opaque subnegotiation payload and swallow them.
                subBuffer_.push_back(kIac);
                subBuffer_.push_back(c);
                state_ = ParseState::SubOption;
            }
            break;
        }
    }
}

int TelnetProtocol::takeOutput(char* buf, size_t len)
{
    const size_t count = std::min(len, output_.size());
    for (size_t i = 0; i < count; ++i) {
        buf[i] = output_.front();
        output_.pop_front();
    }
    return static_cast<int>(count);
}

bool TelnetProtocol::connect(const SessionProfile& profile, std::string& err)
{
    if (!TCPProtocol::connect(profile, err))
        return false;

    resetNegotiation();
    // Preserve the window size captured before connect(). Resetting it to
    // 80x24 here used to overwrite the real terminal size and left `ls`
    // rendered as a single narrow column with wasted space on the right.

    // Proactively announce NAWS support, then send the current window size.
    ourWill_[kOptNaws] = 1;
    const unsigned char willNaws[3] = { kIac, kWill, kOptNaws };
    SocketBase::writeAll(reinterpret_cast<const char*>(willNaws), sizeof(willNaws));
    sendNAWS(cols_, rows_);
    return true;
}

int TelnetProtocol::readSome(char* buf, size_t len, int timeoutMs)
{
    if (len == 0)
        return 0;
    if (!output_.empty())
        return takeOutput(buf, len);
    if (!isOpen())
        return -1;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeoutMs));
    std::vector<char> raw(4096);

    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return 0;
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remaining <= 0)
            return 0;

        const int slice = std::min(remaining, 200);
        const int received = TCPProtocol::readSome(raw.data(), raw.size(), slice);
        if (received > 0) {
            feed(raw.data(), static_cast<size_t>(received));
            if (!output_.empty())
                return takeOutput(buf, len);
            continue;
        }
        if (received < 0)
            return -1;
        // Slice timed out; loop re-checks the overall deadline.
    }
}

bool TelnetProtocol::resize(int cols, int rows)
{
    if (cols > 0 && rows > 0) {
        cols_ = cols;
        rows_ = rows;
    }
    if (!isOpen())
        return false;
    sendNAWS(cols_, rows_);
    return TCPProtocol::resize(cols, rows);
}

std::string TelnetProtocol::status() const
{
    if (!isOpen())
        return "Telnet: not connected";
    return "Telnet " + host_ + ":" + std::to_string(port_);
}

} // namespace tx
