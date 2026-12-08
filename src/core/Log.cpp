#include "Log.h"

#include "StringUtil.h"

#include <windows.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace tx {
namespace {

// Create a single directory, treating "already exists" as success.
bool makeDir(const std::wstring& dir) {
    if (dir.empty()) return true;
    if (CreateDirectoryW(dir.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

// Create every component of a directory path (UTF-16 input).
bool ensureParentDir(const std::wstring& filePath) {
    const size_t pos = filePath.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return true;

    const std::wstring dir = filePath.substr(0, pos);
    if (dir.empty()) return true;

    for (size_t i = 0; i < dir.size(); ++i) {
        if (dir[i] != L'\\' && dir[i] != L'/') continue;
        if (i == 0) continue;
        const std::wstring part = dir.substr(0, i);
        // Skip drive specifiers ("C:") and UNC prefixes ("\\\\").
        if (part.size() <= 2) continue;
        if (part.back() == L':') continue;
        if (!makeDir(part)) return false;
    }
    return makeDir(dir);
}

std::string lastErrorText(const std::string& what) {
    const DWORD code = GetLastError();
    return what + " (Windows error " + std::to_string(code) + ")";
}

} // namespace

SessionLog::~SessionLog() {
    close();
}

bool SessionLog::open(const std::string& path, std::string& err) {
    close();
    path_.clear();

    const std::wstring wide = utf8ToWide(path);
    if (wide.empty()) {
        err = "invalid UTF-8 log path";
        return false;
    }
    if (!ensureParentDir(wide)) {
        err = lastErrorText("failed to create log directory");
        return false;
    }

    fp_ = _wfopen(wide.c_str(), L"ab");
    if (fp_ == nullptr) {
        err = "failed to open log file: " + path;
        return false;
    }
    path_ = path;
    return true;
}

void SessionLog::write(const char* data, size_t len) {
    if (fp_ == nullptr || data == nullptr || len == 0) return;
    std::fwrite(data, 1, len, fp_);
}

void SessionLog::close() {
    if (fp_ != nullptr) {
        std::fclose(fp_);
        fp_ = nullptr;
    }
}

bool SessionLog::isOpen() const {
    return fp_ != nullptr;
}

std::string SessionLog::path() const {
    return path_;
}

} // namespace tx
