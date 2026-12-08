#pragma once

#include "../core/Types.h"

#include <atomic>

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace tx {

// Local shell backend. Uses ConPTY when available, otherwise falls back to
// anonymous pipes with a CREATE_NO_WINDOW child process.
class ShellProtocol : public Protocol {
public:
    ShellProtocol() = default;
    ~ShellProtocol() override { close(); }

    bool connect(const SessionProfile& profile, std::string& err) override;
    void close() override;
    bool isOpen() const override;
    int readSome(char* buf, size_t len, int timeoutMs) override;
    bool writeAll(const char* data, size_t len) override;
    void setInitialSize(int cols, int rows) override;
    bool resize(int cols, int rows) override;
    std::string status() const override;

private:
    bool startConPty(const std::wstring& command, const std::wstring& workingDir,
                     std::string& err);
    bool startPipes(const std::wstring& command, const std::wstring& workingDir,
                    std::string& err);
    void cleanupAfterFailure();
    void releaseResources();

    HANDLE hInWrite_ = nullptr;  // parent writes child's stdin here
    HANDLE hOutRead_ = nullptr;   // parent reads child's stdout here
    HANDLE hInRead_ = nullptr;    // ConPTY: console-side stdin (kept open)
    HANDLE hOutWrite_ = nullptr;  // ConPTY: console-side stdout (kept open)
    HANDLE hProcess_ = nullptr;
    HANDLE hThread_ = nullptr;
    HPCON hpc_ = nullptr;

    bool conPty_ = false;
    DWORD pid_ = 0;
    int cols_ = 80;
    int rows_ = 24;
    std::atomic<bool> closed_{true};
};

} // namespace tx
