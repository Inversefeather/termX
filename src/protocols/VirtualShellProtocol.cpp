#include "VirtualShellProtocol.h"

#include "../core/StringUtil.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <sstream>
#include <vector>

namespace tx {
namespace {

std::wstring getEnvW(const wchar_t* name) {
    const DWORD need = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (need == 0) return std::wstring();
    std::wstring value(need, L'\0');
    ::GetEnvironmentVariableW(name, &value[0], need);
    value.resize(need - 1);
    return value;
}

std::wstring currentUserName() {
    wchar_t buf[256] = {};
    DWORD size = static_cast<DWORD>(_countof(buf));
    if (::GetUserNameW(buf, &size) && size > 0) return std::wstring(buf, size - 1);
    return L"user";
}

std::wstring normalizePath(std::wstring path) {
    if (path.empty()) return path;
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.size() > 3 && path.back() == L'\\') path.pop_back();
    return path;
}

bool startsWithI(const std::wstring& value, const std::wstring& prefix) {
    if (value.size() < prefix.size()) return false;
    return ::_wcsnicmp(value.c_str(), prefix.c_str(), prefix.size()) == 0;
}

bool isWideCodepoint(uint32_t cp) {
    return (cp >= 0x1100 && cp <= 0x115F) ||
           (cp >= 0x2329 && cp <= 0x232A) ||
           (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) ||
           (cp >= 0xAC00 && cp <= 0xD7A3) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFE10 && cp <= 0xFE19) ||
           (cp >= 0xFE30 && cp <= 0xFE6F) ||
           (cp >= 0xFF00 && cp <= 0xFF60) ||
           (cp >= 0xFFE0 && cp <= 0xFFE6) ||
           (cp >= 0x1F300 && cp <= 0x1F64F) ||
           (cp >= 0x1F900 && cp <= 0x1F9FF) ||
           (cp >= 0x20000 && cp <= 0x3FFFD);
}

int displayWidth(const std::string& utf8) {
    const std::wstring wide = utf8ToWide(utf8);
    int width = 0;
    for (size_t i = 0; i < wide.size(); ++i) {
        const uint32_t cp = static_cast<uint32_t>(wide[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < wide.size()) {
            const uint32_t lo = static_cast<uint32_t>(wide[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                const uint32_t full = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                width += isWideCodepoint(full) ? 2 : 2; // surrogate pairs occupy 2 cells
                ++i;
                continue;
            }
        }
        width += isWideCodepoint(cp) ? 2 : 1;
    }
    return width;
}

std::string truncateDisplay(const std::string& text, int maxWidth) {
    if (maxWidth <= 0) return std::string();
    if (displayWidth(text) <= maxWidth) return text;

    const std::wstring wide = utf8ToWide(text);
    std::wstring out;
    int used = displayWidth("\xE2\x80\xA6"); // ellipsis
    if (used > maxWidth) return std::string();
    for (size_t i = 0; i < wide.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(wide[i]);
        int step = 1;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < wide.size()) {
            uint32_t lo = static_cast<uint32_t>(wide[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                step = 2;
            }
        }
        const int w = step == 2 ? 2 : (isWideCodepoint(cp) ? 2 : 1);
        if (used + w > maxWidth) break;
        out.append(wide, i, static_cast<size_t>(step));
        used += w;
        i += static_cast<size_t>(step - 1);
    }
    return "\xE2\x80\xA6" + wideToUtf8(out);
}

size_t prevUtf8Pos(const std::string& s, size_t pos) {
    if (pos == 0) return 0;
    size_t p = pos - 1;
    while (p > 0 && (static_cast<unsigned char>(s[p]) & 0xC0) == 0x80) --p;
    return p;
}

size_t nextUtf8Pos(const std::string& s, size_t pos) {
    if (pos >= s.size()) return s.size();
    size_t p = pos + 1;
    while (p < s.size() && (static_cast<unsigned char>(s[p]) & 0xC0) == 0x80) ++p;
    return p;
}

int utf8Need(unsigned char b) {
    if (b < 0x80) return 0;
    if (b >= 0xC2 && b < 0xE0) return 2;
    if (b >= 0xE0 && b < 0xF0) return 3;
    if (b >= 0xF0 && b < 0xF5) return 4;
    return -1;
}

std::vector<std::string> tokenize(const std::string& command) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    bool hasContent = false;
    char quote = 0;
    for (size_t i = 0; i < command.size(); ++i) {
        const char c = command[i];
        if (quoted) {
            if (c == quote) quoted = false;
            else cur.push_back(c);
        } else if (c == '"' || c == '\'') {
            quoted = true;
            quote = c;
            hasContent = true;
        } else if (std::isspace(static_cast<unsigned char>(c))) {
            if (hasContent || !cur.empty()) out.push_back(cur);
            cur.clear();
            hasContent = false;
        } else {
            cur.push_back(c);
            hasContent = true;
        }
    }
    if (hasContent || !cur.empty()) out.push_back(cur);
    return out;
}

std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool isValidUtf8(const std::string& s) {
    if (s.empty()) return true;
    const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                        s.data(), static_cast<int>(s.size()),
                                        nullptr, 0);
    return n > 0;
}

std::string replaceBackslashes(const std::wstring& value) {
    std::wstring copy = value;
    std::replace(copy.begin(), copy.end(), L'\\', L'/');
    return wideToUtf8(copy);
}

} // namespace

bool VirtualShellProtocol::connect(const SessionProfile& profile, std::string& err) {
    close();

    std::lock_guard<std::mutex> lock(mu_);
    user_ = currentUserName();
    std::wstring profileDir = getEnvW(L"USERPROFILE");
    if (profileDir.empty()) profileDir = L"C:\\Users\\" + user_;
    root_ = normalizePath(profileDir);
    cwd_ = root_;
    if (!profile.workingDir.empty()) cwd_ = resolveWidePathLocked(utf8ToWide(profile.workingDir));
    prevDir_ = cwd_;

    history_.clear();
    histPos_ = 0;
    line_.clear();
    draft_.clear();
    cursor_ = 0;
    inputUtf8_.clear();
    inputUtf8Need_ = 0;
    escBuf_.clear();
    inEscape_ = false;
    out_.clear();
    outPos_ = 0;

    promptAnsi_ = makePromptLocked();
    promptText_.clear();
    emitLocked(promptAnsi_);
    closed_ = false;
    err.clear();
    return true;
}

void VirtualShellProtocol::closeLocked() {
    if (closed_) return;
    closed_ = true;
    cv_.notify_all();
}

void VirtualShellProtocol::close() {
    std::lock_guard<std::mutex> lock(mu_);
    closeLocked();
}

bool VirtualShellProtocol::isOpen() const {
    std::lock_guard<std::mutex> lock(mu_);
    return !closed_;
}

int VirtualShellProtocol::readSome(char* buf, size_t len, int timeoutMs) {
    if (len == 0) return 0;
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, std::chrono::milliseconds(std::max(0, timeoutMs)), [&] {
        return outPos_ < out_.size() || closed_;
    });
    if (outPos_ >= out_.size()) return closed_ ? -1 : 0;

    const size_t available = out_.size() - outPos_;
    const size_t n = std::min(len, available);
    std::memcpy(buf, out_.data() + outPos_, n);
    outPos_ += n;
    if (outPos_ >= out_.size()) {
        out_.clear();
        outPos_ = 0;
    }
    return static_cast<int>(n);
}

void VirtualShellProtocol::emitLocked(const std::string& text) {
    if (text.empty()) return;
    out_ += text;
    cv_.notify_all();
}

void VirtualShellProtocol::printErrorLocked(const std::string& message) {
    emitLocked("\x1b[31m" + message + "\x1b[0m\r\n");
}

std::string VirtualShellProtocol::makePromptLocked() {
    const std::string date = formatTime("%Y-%m-%d");
    const std::string time = formatTime("%H:%M.%S");
    std::string path = logicalPathLocked();

    const int fixedWidth = displayWidth(" " + date + "  " + time + "  ") + 4;
    path = truncateDisplay(path, std::max(3, cols_ - fixedWidth - 6));
    promptText_ = " " + date + "  " + time + "  " + path + " ";

    std::string ansi;
    ansi += "\x1b[30;48;2;0;166;198m " + date + " ";
    ansi += "\x1b[30;48;2;70;190;110m " + time + " ";
    ansi += "\x1b[30;48;2;235;214;78m " + path + " ";
    ansi += "\x1b[0m ";
    return ansi;
}

void VirtualShellProtocol::refreshLineLocked() {
    emitLocked("\r" + promptAnsi_ + line_ + "\x1b[K");
    const int trailing = displayWidth(line_.substr(cursor_));
    if (trailing > 0) emitLocked("\x1b[" + std::to_string(trailing) + "D");
}

void VirtualShellProtocol::insertTextLocked(const std::string& text) {
    if (text.empty()) return;
    line_.insert(cursor_, text);
    cursor_ += text.size();
    if (histPos_ != history_.size()) {
        histPos_ = history_.size();
        draft_ = line_;
    }
    refreshLineLocked();
}

bool VirtualShellProtocol::writeAll(const char* data, size_t len) {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || data == nullptr) return false;

    for (size_t i = 0; i < len; ++i) {
        const unsigned char b = static_cast<unsigned char>(data[i]);

        if (inEscape_) {
            escBuf_.push_back(static_cast<char>(b));
            if (b == 0x1B) {
                escBuf_ = "\x1b";
                continue;
            }
            if (b >= 0x40 && b <= 0x7E) {
                const std::string seq = escBuf_;
                escBuf_.clear();
                inEscape_ = false;
                inputUtf8_.clear();
                inputUtf8Need_ = 0;
                handleEscapeLocked(seq);
            }
            continue;
        }

        if (b == 0x1B) {
            inEscape_ = true;
            escBuf_ = "\x1b";
            inputUtf8_.clear();
            inputUtf8Need_ = 0;
            continue;
        }
        if (b == '\r' || b == '\n') {
            inputUtf8_.clear();
            inputUtf8Need_ = 0;
            submitLineLocked();
            continue;
        }
        if (b == 0x03) { // Ctrl+C
            inputUtf8_.clear();
            inputUtf8Need_ = 0;
            emitLocked("^C\r\n");
            line_.clear();
            cursor_ = 0;
            histPos_ = history_.size();
            promptAnsi_ = makePromptLocked();
            emitLocked(promptAnsi_);
            continue;
        }
        if (b == 0x0C) { // Ctrl+L
            inputUtf8_.clear();
            inputUtf8Need_ = 0;
            emitLocked("\x1b[H\x1b[2J");
            promptAnsi_ = makePromptLocked();
            refreshLineLocked();
            continue;
        }
        if (b == 0x04) { // Ctrl+D
            if (line_.empty()) {
                emitLocked("\r\n[TermX] 虚拟 Shell 已退出\r\n");
                closeLocked();
                return true;
            }
            continue;
        }
        if (b == 0x7F || b == 0x08) {
            inputUtf8_.clear();
            inputUtf8Need_ = 0;
            if (cursor_ > 0) {
                const size_t start = prevUtf8Pos(line_, cursor_);
                line_.erase(start, cursor_ - start);
                cursor_ = start;
                if (histPos_ != history_.size()) draft_ = line_;
                refreshLineLocked();
            }
            continue;
        }
        if (b == '\t') {
            inputUtf8_.clear();
            inputUtf8Need_ = 0;
            tabCompleteLocked();
            continue;
        }
        if (b < 0x20) continue;

        if (b >= 0x80) {
            const int need = utf8Need(b);
            if (need <= 0) {
                inputUtf8_.clear();
                inputUtf8Need_ = 0;
                continue;
            }
            inputUtf8_.push_back(static_cast<char>(b));
            inputUtf8Need_ = need - 1;
            if (inputUtf8Need_ == 0) {
                insertTextLocked(inputUtf8_);
                inputUtf8_.clear();
            }
        } else {
            insertTextLocked(std::string(1, static_cast<char>(b)));
        }
    }
    return true;
}

void VirtualShellProtocol::handleEscapeLocked(const std::string& seq) {
    if (seq == "\x1b[A") historyPrevLocked();
    else if (seq == "\x1b[B") historyNextLocked();
    else if (seq == "\x1b[C") cursorRightLocked();
    else if (seq == "\x1b[D") cursorLeftLocked();
    else if (seq == "\x1b[H") { cursor_ = 0; refreshLineLocked(); }
    else if (seq == "\x1b[F") { cursor_ = line_.size(); refreshLineLocked(); }
    else if (seq == "\x1b[3~") deleteCharLocked();
    else if (seq == "\x1b[Z") tabCompleteLocked();
}

void VirtualShellProtocol::historyPrevLocked() {
    if (history_.empty()) return;
    if (histPos_ == history_.size()) draft_ = line_;
    if (histPos_ > 0) --histPos_;
    line_ = history_[histPos_];
    cursor_ = line_.size();
    refreshLineLocked();
}

void VirtualShellProtocol::historyNextLocked() {
    if (histPos_ >= history_.size()) return;
    ++histPos_;
    line_ = (histPos_ == history_.size()) ? draft_ : history_[histPos_];
    cursor_ = line_.size();
    refreshLineLocked();
}

void VirtualShellProtocol::cursorLeftLocked() {
    if (cursor_ == 0) return;
    const size_t next = prevUtf8Pos(line_, cursor_);
    const int width = displayWidth(line_.substr(next, cursor_ - next));
    cursor_ = next;
    refreshLineLocked();
    if (width > 1) emitLocked("\x1b[" + std::to_string(width - 1) + "D");
}

void VirtualShellProtocol::cursorRightLocked() {
    if (cursor_ >= line_.size()) return;
    const size_t next = nextUtf8Pos(line_, cursor_);
    const int width = displayWidth(line_.substr(cursor_, next - cursor_));
    cursor_ = next;
    refreshLineLocked();
    if (width > 1) emitLocked("\x1b[" + std::to_string(width - 1) + "C");
}

void VirtualShellProtocol::deleteCharLocked() {
    if (cursor_ >= line_.size()) return;
    const size_t next = nextUtf8Pos(line_, cursor_);
    line_.erase(cursor_, next - cursor_);
    refreshLineLocked();
}

void VirtualShellProtocol::tabCompleteLocked() {
    size_t start = cursor_;
    while (start > 0 && !std::isspace(static_cast<unsigned char>(line_[start - 1]))) --start;
    const std::string prefix = line_.substr(start, cursor_ - start);
    if (prefix.find('/') != std::string::npos || prefix.find('\\') != std::string::npos) return;

    const std::wstring pattern = utf8ToWide(prefix) + L"*";
    const std::wstring search = cwd_ + L"\\" + pattern;
    WIN32_FIND_DATAW fd{};
    HANDLE h = ::FindFirstFileW(search.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    std::vector<std::string> matches;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::string name = wideToUtf8(fd.cFileName);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) name += "/";
        matches.push_back(name);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);

    if (matches.empty()) return;
    if (matches.size() == 1) {
        const std::string replacement = matches[0];
        line_.replace(start, cursor_ - start, replacement);
        cursor_ = start + replacement.size();
        refreshLineLocked();
        return;
    }

    emitLocked("\r\n");
    for (const auto& name : matches) emitLocked(name + "  ");
    emitLocked("\r\n");
    refreshLineLocked();
}

void VirtualShellProtocol::submitLineLocked() {
    emitLocked("\r\n");
    std::string command = trim(line_);
    line_.clear();
    draft_.clear();
    cursor_ = 0;
    histPos_ = history_.size();

    if (!command.empty() &&
        (history_.empty() || history_.back() != command)) {
        history_.push_back(command);
    }

    const std::vector<std::string> parsed = tokenize(command);
    const std::string cmd = parsed.empty() ? std::string() : lowerAscii(parsed[0]);
    if (cmd == "exit" || cmd == "quit") {
        emitLocked("[TermX] 虚拟 Shell 已退出\r\n");
        closeLocked();
        return;
    }

    runCommandLocked(command);
    promptAnsi_ = makePromptLocked();
    emitLocked(promptAnsi_);
}

std::wstring VirtualShellProtocol::resolveWidePathLocked(const std::wstring& input) const {
    std::wstring value = input;
    if (value.empty()) return cwd_;
    std::replace(value.begin(), value.end(), L'/', L'\\');

    std::wstring candidate;
    if (value == L"~") {
        candidate = root_;
    } else if (value.rfind(L"~\\", 0) == 0) {
        candidate = root_ + value.substr(1);
    } else if (value.size() >= 3 && value[1] == L':' && value[2] == L'\\') {
        candidate = value;
    } else if (value[0] == L'\\') {
        candidate = value;
    } else {
        candidate = cwd_ + L"\\" + value;
    }

    std::vector<wchar_t> buffer(4096, L'\0');
    const DWORD written = ::GetFullPathNameW(candidate.c_str(),
        static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    if (written == 0 || written >= buffer.size()) return normalizePath(candidate);
    return normalizePath(std::wstring(buffer.data(), written));
}

std::wstring VirtualShellProtocol::resolvePathLocked(const std::string& input) const {
    std::string value = input;
    if (!value.empty()) {
        const std::string home = "/home/" + lowerAscii(wideToUtf8(user_));
        const std::string lower = lowerAscii(value);
        if (lower == "~") return root_;
        if (lower.rfind(home + "/", 0) == 0) {
            std::wstring rest = utf8ToWide(value.substr(home.size()));
            return resolveWidePathLocked(root_ + rest);
        }
        if (value.size() >= 3 && value[0] == '/' &&
            std::isalpha(static_cast<unsigned char>(value[1])) && value[2] == '/') {
            std::wstring drive(1, static_cast<wchar_t>(std::toupper(static_cast<unsigned char>(value[1]))));
            drive += L":\\";
            drive += utf8ToWide(value.substr(3));
            return resolveWidePathLocked(drive);
        }
    }
    return resolveWidePathLocked(utf8ToWide(value));
}

std::string VirtualShellProtocol::logicalPathLocked() const {
    if (startsWithI(cwd_, root_)) {
        std::wstring rest = cwd_.substr(root_.size());
        if (!rest.empty() && rest[0] == L'\\') rest.erase(0, 1);
        std::string out = "/home/" + wideToUtf8(user_);
        if (!rest.empty()) out += "/" + replaceBackslashes(rest);
        return out;
    }
    if (cwd_.size() >= 3 && cwd_[1] == L':') {
        std::string drive(1, static_cast<char>(std::tolower(static_cast<unsigned char>(cwd_[0]))));
        std::string rest = replaceBackslashes(cwd_.substr(3));
        return "/" + drive + (rest.empty() ? std::string() : "/" + rest);
    }
    return replaceBackslashes(cwd_);
}

std::string VirtualShellProtocol::readTextFileLocked(const std::wstring& path) const {
    HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::string();

    LARGE_INTEGER size{};
    std::string data;
    if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart <= (64LL * 1024 * 1024)) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        if (!::ReadFile(h, &data[0], static_cast<DWORD>(data.size()), &read, nullptr)) {
            data.clear();
        } else {
            data.resize(read);
        }
    }
    ::CloseHandle(h);

    if (isValidUtf8(data)) return data;
    return gbkToUtf8(data);
}

void VirtualShellProtocol::runCommandLocked(const std::string& command) {
    const std::vector<std::string> args = tokenize(command);
    if (args.empty()) return;
    const std::string cmd = lowerAscii(args[0]);

    if (cmd == "help" || cmd == "?") {
        emitLocked(
            "Built-in commands:\r\n"
            "  help                 show this help\r\n"
            "  pwd [-r]             logical or real working directory\r\n"
            "  cd [path|~|-]        change directory\r\n"
            "  ls [path]            list directory (dir alias)\r\n"
            "  cat <file>           print a text file (type alias)\r\n"
            "  echo <text>          print text\r\n"
            "  mkdir <dir>          create a directory\r\n"
            "  rmdir <dir>          remove an empty directory\r\n"
            "  rm <file>            delete a file\r\n"
            "  touch <file>         create an empty file\r\n"
            "  history              show command history\r\n"
            "  date / time          current local date and time\r\n"
            "  whoami               current user name\r\n"
            "  env                  useful environment variables\r\n"
            "  clear                clear the screen\r\n"
            "  exit / quit          close this virtual shell\r\n"
            "Keys: Up/Down history, Left/Right edit, Tab complete, Ctrl+L clear, Ctrl+C cancel\r\n");
        return;
    }

    if (cmd == "pwd") {
        const bool real = args.size() > 1 && lowerAscii(args[1]) == "-r";
        emitLocked(real ? wideToUtf8(cwd_) + "\r\n" : logicalPathLocked() + "\r\n");
        return;
    }

    if (cmd == "cd") {
        std::wstring target = cwd_;
        if (args.size() > 1) {
            if (args[1] == "-") target = prevDir_;
            else target = resolvePathLocked(args[1]);
        } else {
            target = root_;
        }
        DWORD attr = ::GetFileAttributesW(target.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            printErrorLocked("cd: 目录不存在: " + wideToUtf8(target));
            return;
        }
        prevDir_ = cwd_;
        cwd_ = target;
        promptAnsi_ = makePromptLocked();
        return;
    }

    if (cmd == "ls" || cmd == "dir") {
        std::wstring dir = args.size() > 1 ? resolvePathLocked(args[1]) : cwd_;
        const std::wstring pattern = dir + L"\\*";
        WIN32_FIND_DATAW fd{};
        HANDLE h = ::FindFirstFileW(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            printErrorLocked("ls: 无法打开目录: " + wideToUtf8(dir));
            return;
        }

        struct Entry {
            std::string name;
            bool isDir = false;
            bool isExe = false;
        };
        auto isExecutableName = [](const std::string& value) {
            const std::string v = lowerAscii(value);
            static const char* exts[] = {".exe", ".com", ".bat", ".cmd", ".ps1"};
            for (const char* ext : exts) {
                const std::string e(ext);
                if (v.size() >= e.size() && v.compare(v.size() - e.size(), e.size(), e) == 0)
                    return true;
            }
            return false;
        };

        std::vector<Entry> entries;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            Entry item;
            item.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            item.name = wideToUtf8(fd.cFileName) + (item.isDir ? "/" : "");
            item.isExe = !item.isDir && isExecutableName(item.name);
            entries.push_back(item);
        } while (::FindNextFileW(h, &fd));
        ::FindClose(h);

        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return lowerAscii(a.name) < lowerAscii(b.name);
        });
        if (entries.empty()) return;

        const int count = static_cast<int>(entries.size());
        const int gutter = 2;
        const int maxCols = std::min(count, 16);
        int cols = 1;
        for (int candidate = maxCols; candidate >= 1; --candidate) {
            const int rows = (count + candidate - 1) / candidate;
            int total = gutter * (candidate - 1);
            for (int c = 0; c < candidate; ++c) {
                int width = 0;
                for (int r = 0; r < rows; ++r) {
                    const int idx = c * rows + r;
                    if (idx < count) width = std::max(width, displayWidth(entries[idx].name));
                }
                total += width;
            }
            if (total <= cols_) { cols = candidate; break; }
        }

        const int rows = (count + cols - 1) / cols;
        std::vector<int> widths(static_cast<size_t>(cols), 0);
        for (int c = 0; c < cols; ++c) {
            for (int r = 0; r < rows; ++r) {
                const int idx = c * rows + r;
                if (idx < count)
                    widths[static_cast<size_t>(c)] =
                        std::max(widths[static_cast<size_t>(c)], displayWidth(entries[idx].name));
            }
        }

        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const int idx = c * rows + r;
                if (idx >= count) continue;
                const Entry& item = entries[static_cast<size_t>(idx)];
                const std::string color = item.isDir ? "\x1b[1;34m" :
                                          (item.isExe ? "\x1b[1;32m" : "");
                emitLocked(color + item.name + (color.empty() ? "" : "\x1b[0m"));
                if (c + 1 < cols) {
                    const int pad = widths[static_cast<size_t>(c)] - displayWidth(item.name) + gutter;
                    emitLocked(std::string(static_cast<size_t>(std::max(1, pad)), ' '));
                }
            }
            emitLocked("\r\n");
        }
        return;
    }

    if (cmd == "cat" || cmd == "type") {
        if (args.size() < 2) { printErrorLocked("cat: 缺少文件名"); return; }
        const std::wstring path = resolvePathLocked(args[1]);
        const std::string text = readTextFileLocked(path);
        if (text.empty() && ::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            printErrorLocked("cat: 文件不存在: " + wideToUtf8(path));
            return;
        }
        emitLocked(text);
        if (text.empty() || text.back() != '\n') emitLocked("\r\n");
        return;
    }

    if (cmd == "echo") {
        for (size_t i = 1; i < args.size(); ++i) {
            if (i > 1) emitLocked(" ");
            emitLocked(args[i]);
        }
        emitLocked("\r\n");
        return;
    }

    if (cmd == "mkdir") {
        if (args.size() < 2) { printErrorLocked("mkdir: 缺少目录名"); return; }
        const std::wstring path = resolvePathLocked(args[1]);
        if (!::CreateDirectoryW(path.c_str(), nullptr) && ::GetLastError() != ERROR_ALREADY_EXISTS) {
            printErrorLocked("mkdir: 创建失败: " + wideToUtf8(path));
        }
        return;
    }

    if (cmd == "rmdir") {
        if (args.size() < 2) { printErrorLocked("rmdir: 缺少目录名"); return; }
        const std::wstring path = resolvePathLocked(args[1]);
        if (!::RemoveDirectoryW(path.c_str())) printErrorLocked("rmdir: 删除失败: " + wideToUtf8(path));
        return;
    }

    if (cmd == "rm") {
        if (args.size() < 2) { printErrorLocked("rm: 缺少文件名"); return; }
        const std::wstring path = resolvePathLocked(args[1]);
        if (!::DeleteFileW(path.c_str())) printErrorLocked("rm: 删除失败: " + wideToUtf8(path));
        return;
    }

    if (cmd == "touch") {
        if (args.size() < 2) { printErrorLocked("touch: 缺少文件名"); return; }
        const std::wstring path = resolvePathLocked(args[1]);
        HANDLE h = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) printErrorLocked("touch: 创建失败: " + wideToUtf8(path));
        else ::CloseHandle(h);
        return;
    }

    if (cmd == "history") {
        for (size_t i = 0; i < history_.size(); ++i)
            emitLocked(std::to_string(i + 1) + "  " + history_[i] + "\r\n");
        return;
    }

    if (cmd == "date" || cmd == "time") {
        emitLocked(formatTime("%Y-%m-%d %H:%M:%S") + "\r\n");
        return;
    }

    if (cmd == "whoami") {
        emitLocked(wideToUtf8(user_) + "\r\n");
        return;
    }

    if (cmd == "env") {
        const wchar_t* names[] = {L"USERPROFILE", L"USERNAME", L"COMPUTERNAME", L"TEMP"};
        for (const wchar_t* name : names) {
            const std::wstring value = getEnvW(name);
            emitLocked(wideToUtf8(name) + "=" + wideToUtf8(value) + "\r\n");
        }
        return;
    }

    if (cmd == "clear") {
        emitLocked("\x1b[H\x1b[2J");
        return;
    }

    if (cmd == "ver" || cmd == "version") {
        emitLocked("TermX Virtual Shell 1.2.0\r\n");
        return;
    }

    printErrorLocked("termx: 未知命令: " + args[0] + " (输入 help 查看命令)");
}

bool VirtualShellProtocol::resize(int cols, int rows) {
    std::lock_guard<std::mutex> lock(mu_);
    cols_ = std::max(1, cols);
    rows_ = std::max(1, rows);
    if (!closed_) {
        promptAnsi_ = makePromptLocked();
        refreshLineLocked();
    }
    return true;
}

std::string VirtualShellProtocol::status() const {
    std::lock_guard<std::mutex> lock(mu_);
    return "TermX Virtual Shell - " + logicalPathLocked();
}

} // namespace tx
