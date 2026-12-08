#include "ScriptEngine.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>

namespace tx {
namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Extract the first quoted string starting at/after `from`. Supports single
// and double quotes and common escape sequences.
bool quotedArg(const std::string& line, size_t from, std::string& out, size_t& end) {
    size_t p = line.find_first_of("\"'", from);
    if (p == std::string::npos) return false;
    const char q = line[p];
    std::string res;
    for (size_t i = p + 1; i < line.size(); ++i) {
        char c = line[i];
        if (c == '\\' && i + 1 < line.size()) {
            char n = line[++i];
            switch (n) {
            case 'n': res.push_back('\n'); break;
            case 'r': res.push_back('\r'); break;
            case 't': res.push_back('\t'); break;
            case 'e': res.push_back('\x1b'); break;
            case '\\': res.push_back('\\'); break;
            case '\'': res.push_back('\''); break;
            case '"': res.push_back('"'); break;
            default: res.push_back('\\'); res.push_back(n); break;
            }
            continue;
        }
        if (c == q) { out = res; end = i + 1; return true; }
        res.push_back(c);
    }
    return false;
}

int firstInt(const std::string& line, size_t from, int fallback) {
    size_t p = from;
    while (p < line.size() && !std::isdigit(static_cast<unsigned char>(line[p]))) ++p;
    if (p >= line.size()) return fallback;
    return std::atoi(line.c_str() + p);
}

// Try to recognize a crt automation call on a line. Returns true if handled.
bool parseApiLine(const std::string& raw, ScriptStep& step) {
    const std::string l = lower(raw);
    std::string payload;
    size_t end = 0;

    // Send: crt.Screen.Send("...") / crt.Screen.Send "..." / Screen.Send(...)
    if (l.find("screen.send(") != std::string::npos ||
        l.find("screen.send ") != std::string::npos ||
        l.find(".send(") != std::string::npos) {
        if (!quotedArg(raw, 0, payload, end)) return false;
        step.kind = ScriptStep::Kind::Send;
        step.text = payload;
        return true;
    }
    // WaitForString(needle[, seconds])
    if (l.find("waitforstring") != std::string::npos) {
        if (!quotedArg(raw, 0, payload, end)) return false;
        // SecureCRT's timeout is in seconds; parse the number after the closing quote.
        int secs = firstInt(raw, end, 5);
        step.kind = ScriptStep::Kind::WaitForString;
        step.text = payload;
        step.timeoutMs = std::max(200, secs * 1000);
        return true;
    }
    // Sleep(ms) / WScript.Sleep ms
    if (l.find("sleep") != std::string::npos) {
        int ms = firstInt(raw, 0, 0);
        step.kind = ScriptStep::Kind::Sleep;
        step.timeoutMs = std::max(0, ms);
        return true;
    }
    // Print: crt.Print(...) / crt.Dialog.MessageBox(...) / print(...) / echo
    if (l.find(".print(") != std::string::npos ||
        l.find("messagebox(") != std::string::npos ||
        l.find("print(") != std::string::npos) {
        if (!quotedArg(raw, 0, payload, end)) payload = raw;
        step.kind = ScriptStep::Kind::Print;
        step.text = payload;
        return true;
    }
    return false;
}

// Shell/bat/text: @directives, otherwise each line is a keystroke stream.
bool parseLineScript(const std::string& raw, ScriptStep& step) {
    std::string line = trim(raw);
    if (line.empty()) return false;

    // Shebang and batch @echo off are not keystrokes.
    if (line.compare(0, 2, "#!") == 0) return false;
    if (lower(line) == "echo off" || lower(line) == "@echo off") return false;

    // A directive may be written directly (@wait ...) or inside a comment
    // (# @wait ..., REM @sleep ..., :: @echo ...). Plain comments are skipped.
    bool directive = (!line.empty() && line[0] == '@');
    if (!directive) {
        std::string commentBody;
        if (line[0] == '#') commentBody = line.substr(1);
        else if (lower(line).compare(0, 4, "rem ") == 0) commentBody = line.substr(4);
        else if (line.compare(0, 2, "::") == 0) commentBody = line.substr(2);
        if (!commentBody.empty()) {
            commentBody = trim(commentBody);
            if (commentBody.empty() || commentBody[0] != '@') return false; // plain comment
            line = commentBody;
            directive = true;
        }
    }
    if (directive) line = trim(line.substr(1)); // drop leading '@'
    if (line.empty()) return false;
    const std::string l = lower(line);

    if (l.compare(0, 5, "wait ") == 0) {
        step.kind = ScriptStep::Kind::WaitForString;
        step.text = trim(line.substr(5));
        step.timeoutMs = 5000;
        return true;
    }
    if (l.compare(0, 6, "sleep ") == 0) {
        step.kind = ScriptStep::Kind::Sleep;
        step.timeoutMs = std::max(0, std::atoi(line.c_str() + 6));
        return true;
    }
    if (directive && (l.compare(0, 5, "echo ") == 0 || l.compare(0, 6, "print ") == 0)) {
        step.kind = ScriptStep::Kind::Print;
        step.text = trim(line.substr(l.compare(0, 5, "echo ") == 0 ? 5 : 6));
        return true;
    }
    // Everything else (including `echo hi`) is typed as a command.
    if (l.compare(0, 4, "rem ") == 0 || l.compare(0, 2, "::") == 0) return false;
    step.kind = ScriptStep::Kind::Send;
    step.text = line;
    return true;
}

} // namespace

ScriptFormat detectScriptFormat(const std::string& path) {
    const std::string l = lower(path);
    size_t dot = l.find_last_of('.');
    if (dot == std::string::npos) return ScriptFormat::Text;
    const std::string ext = l.substr(dot);
    if (ext == ".py") return ScriptFormat::Python;
    if (ext == ".vbs") return ScriptFormat::VBScript;
    if (ext == ".js") return ScriptFormat::JavaScript;
    if (ext == ".sh" || ext == ".bash" || ext == ".zsh") return ScriptFormat::Shell;
    if (ext == ".bat" || ext == ".cmd") return ScriptFormat::Batch;
    if (ext == ".ps1") return ScriptFormat::PowerShell;
    return ScriptFormat::Text;
}

const char* scriptFormatName(ScriptFormat f) {
    switch (f) {
    case ScriptFormat::Python: return "python";
    case ScriptFormat::VBScript: return "vbs";
    case ScriptFormat::JavaScript: return "js";
    case ScriptFormat::Shell: return "shell";
    case ScriptFormat::Batch: return "bat";
    case ScriptFormat::PowerShell: return "powershell";
    default: return "text";
    }
}

std::string decodeEscapes(const std::string& s) {
    std::string res;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) { res.push_back(s[i]); continue; }
        const char n = s[++i];
        switch (n) {
        case 'n': res.push_back('\n'); break;
        case 'r': res.push_back('\r'); break;
        case 't': res.push_back('\t'); break;
        case 'e': res.push_back('\x1b'); break;
        case '\\': res.push_back('\\'); break;
        default:
            if (n == 'x' && i + 2 < s.size()) {
                int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    res.push_back(static_cast<char>(hi * 16 + lo));
                    i += 2;
                    break;
                }
            }
            res.push_back('\\'); res.push_back(n); break;
        }
    }
    return res;
}

std::vector<ScriptStep> parseScript(const std::string& src, ScriptFormat fmt,
                                    std::string& err) {
    err.clear();
    std::vector<ScriptStep> steps;
    const bool lineMode = (fmt == ScriptFormat::Shell ||
                           fmt == ScriptFormat::Batch ||
                           fmt == ScriptFormat::Text);
    size_t start = 0;
    while (start <= src.size()) {
        size_t nl = src.find('\n', start);
        std::string raw = src.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        ScriptStep step;
        bool handled = lineMode ? parseLineScript(raw, step) : parseApiLine(raw, step);
        if (handled) {
            if (step.kind == ScriptStep::Kind::Send ||
                step.kind == ScriptStep::Kind::WaitForString)
                step.text = decodeEscapes(step.text);
            steps.push_back(step);
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return steps;
}

std::string::size_type findConsume(const std::string& capture,
                                   std::string::size_type pos,
                                   const std::string& needle) {
    if (needle.empty()) return pos;
    if (pos > capture.size()) pos = capture.size();
    const std::string::size_type found = capture.find(needle, pos);
    if (found == std::string::npos) return std::string::npos;
    return found + needle.size();
}

void ScriptCapture::append(const std::string& text) {
    if (text.empty()) return;
    {
        std::lock_guard<std::mutex> lk(m_);
        buf_ += text;
        // Keep the buffer bounded while protecting the un-consumed tail.
        if (buf_.size() > 2u * 1024u * 1024u && pos_ > 1024u * 1024u) {
            buf_.erase(0, pos_);
            pos_ = 0;
        }
    }
    cv_.notify_all();
}

bool ScriptCapture::waitFor(const std::string& needle, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1, timeoutMs));
    std::unique_lock<std::mutex> lk(m_);
    for (;;) {
        const std::string::size_type consumed = findConsume(buf_, pos_, needle);
        if (consumed != std::string::npos) {
            pos_ = consumed;
            return true;
        }
        if (cv_.wait_until(lk, deadline) == std::cv_status::timeout) {
            // Final check after timeout to avoid a lost wakeup.
            const std::string::size_type last = findConsume(buf_, pos_, needle);
            if (last != std::string::npos) { pos_ = last; return true; }
            return false;
        }
    }
}

void ScriptCapture::clear() {
    std::lock_guard<std::mutex> lk(m_);
    buf_.clear();
    pos_ = 0;
}

std::string ScriptCapture::snapshot() const {
    std::lock_guard<std::mutex> lk(m_);
    return buf_.substr(std::min(pos_, buf_.size()));
}

} // namespace tx
