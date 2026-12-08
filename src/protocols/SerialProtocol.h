#pragma once

#include "../core/Types.h"

#include <atomic>
#include <vector>

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace tx {

// Enumerate COM1..COM256 that are present, as plain "COMn" names.
std::vector<std::string> listSerialPorts();

class SerialProtocol : public Protocol {
public:
    SerialProtocol() = default;
    ~SerialProtocol() override { close(); }

    bool connect(const SessionProfile& profile, std::string& err) override;
    void close() override;
    bool isOpen() const override;
    int readSome(char* buf, size_t len, int timeoutMs) override;
    bool writeAll(const char* data, size_t len) override;
    bool resize(int cols, int rows) override;
    std::string status() const override;

private:
    HANDLE handle_ = nullptr;
    std::string portName_;
    uint32_t baudRate_ = 0;
    std::atomic<bool> closed_{true};
};

} // namespace tx
