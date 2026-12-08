#pragma once

#include "../core/Types.h"

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace tx {

// A fully in-process shell. It never starts cmd.exe or any other child
// process: commands are parsed and executed against the local file system
// directly, and the result is fed back as UTF-8 + ANSI text.
//
// The logical root is %USERPROFILE% (normally C:\Users\<name>) and is shown as
// /home/<name> in the prompt, while `pwd -r` prints the real Windows path.
class VirtualShellProtocol : public Protocol {
public:
    bool connect(const SessionProfile& profile, std::string& err) override;
    void close() override;
    bool isOpen() const override;
    int readSome(char* buf, size_t len, int timeoutMs) override;
    bool writeAll(const char* data, size_t len) override;
    bool resize(int cols, int rows) override;
    std::string status() const override;

private:
    void closeLocked();
    void emitLocked(const std::string& text);
    void refreshLineLocked();
    void insertTextLocked(const std::string& text);
    void submitLineLocked();
    void runCommandLocked(const std::string& command);
    void printErrorLocked(const std::string& message);

    void handleEscapeLocked(const std::string& seq);
    void historyPrevLocked();
    void historyNextLocked();
    void cursorLeftLocked();
    void cursorRightLocked();
    void deleteCharLocked();
    void tabCompleteLocked();

    std::string makePromptLocked();
    std::string logicalPathLocked() const;
    std::wstring resolvePathLocked(const std::string& input) const;
    std::wstring resolveWidePathLocked(const std::wstring& input) const;
    std::string readTextFileLocked(const std::wstring& path) const;

    mutable std::mutex mu_;
    std::condition_variable cv_;

    std::string out_;
    size_t outPos_ = 0;
    bool closed_ = true;

    int cols_ = 80;
    int rows_ = 24;

    std::wstring user_;
    std::wstring root_;
    std::wstring cwd_;
    std::wstring prevDir_;

    std::string line_;
    std::string draft_;
    std::vector<std::string> history_;
    size_t histPos_ = 0;
    size_t cursor_ = 0;

    // Incremental UTF-8 assembly for keyboard input.
    std::string inputUtf8_;
    int inputUtf8Need_ = 0;

    // Escape-sequence assembly (arrow keys, Home/End, Delete, Shift+Tab).
    std::string escBuf_;
    bool inEscape_ = false;

    std::string promptText_;
    std::string promptAnsi_;
};

} // namespace tx
