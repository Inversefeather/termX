#include "StringUtil.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <random>
#include <sstream>
#include <utility>

namespace tx {

namespace {

bool isStrictUtf8Data(const char* data, int len) {
    if (len <= 0) return true;
    return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, len, nullptr, 0) > 0;
}

// Bytes belonging to an incomplete UTF-8 sequence at the end of the buffer.
size_t incompleteUtf8Tail(const std::string& s) {
    size_t end = s.size();
    size_t lead = end;
    while (lead > 0) {
        const unsigned char c = static_cast<unsigned char>(s[lead - 1]);
        if (c >= 0x80 && c < 0xC0) --lead;
        else break;
    }
    if (lead == 0) return 0;
    const unsigned char b = static_cast<unsigned char>(s[lead - 1]);
    int need = 0;
    if (b >= 0xC2 && b < 0xE0) need = 2;
    else if (b >= 0xE0 && b < 0xF0) need = 3;
    else if (b >= 0xF0 && b < 0xF5) need = 4;
    else return 0;
    const size_t have = end - (lead - 1);
    return have < static_cast<size_t>(need) ? have : 0;
}

// GBK is a two-byte code page: a trailing lead byte is an unfinished character.
// Walk the whole buffer so pairs are aligned from the start, not guessed from
// the last two bytes (which misidentifies e.g. D6 D0 CE as a pair of D0 CE).
size_t incompleteGbkTail(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b < 0x80) { ++i; continue; }
        if (b >= 0x81 && b <= 0xFE) {
            if (i + 1 >= s.size()) return 1;
            const unsigned char trail = static_cast<unsigned char>(s[i + 1]);
            if (trail >= 0x40 && trail <= 0xFE && trail != 0x7F) {
                i += 2;
                continue;
            }
            return 1;
        }
        ++i;
    }
    return 0;
}

std::string gbkBytesToUtf8(const char* data, int len) {
    if (len <= 0) return std::string();
    int wlen = ::MultiByteToWideChar(936, MB_ERR_INVALID_CHARS, data, len, nullptr, 0);
    if (wlen <= 0)
        wlen = ::MultiByteToWideChar(936, 0, data, len, nullptr, 0);
    if (wlen <= 0) return std::string();
    std::wstring wide(static_cast<size_t>(wlen), L'\0');
    ::MultiByteToWideChar(936, 0, data, len, &wide[0], wlen);
    return wideToUtf8(wide);
}

// Replace only the invalid bytes, preserving every well-formed character.
std::string sanitizeUtf8(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b < 0x80) { out.push_back(static_cast<char>(b)); ++i; continue; }

        int need = 0;
        uint32_t cp = 0;
        uint32_t mincp = 0;
        if (b >= 0xC2 && b < 0xE0)      { need = 2; cp = b & 0x1F; mincp = 0x80; }
        else if (b >= 0xE0 && b < 0xF0) { need = 3; cp = b & 0x0F; mincp = 0x800; }
        else if (b >= 0xF0 && b < 0xF5) { need = 4; cp = b & 0x07; mincp = 0x10000; }
        else { out += "\xEF\xBF\xBD"; ++i; continue; }

        if (i + static_cast<size_t>(need) > s.size()) {
            out += "\xEF\xBF\xBD";
            break;
        }
        bool ok = true;
        for (int k = 1; k < need; ++k) {
            const unsigned char c = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
            if ((c & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (c & 0x3F);
        }
        if (!ok || cp < mincp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            out += "\xEF\xBF\xBD";
            ++i;
            continue;
        }
        out.append(s, i, static_cast<size_t>(need));
        i += static_cast<size_t>(need);
    }
    return out;
}

} // namespace

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(),
                                        static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                        &out[0], len);
    return out;
}

std::string wideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(),
                                        static_cast<int>(s.size()), nullptr, 0,
                                        nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                        &out[0], len, nullptr, nullptr);
    return out;
}

std::string gbkToUtf8(const std::string& s) {
    if (s.empty()) return std::string();
    const int wlen = MultiByteToWideChar(936, 0, s.c_str(),
                                         static_cast<int>(s.size()), nullptr, 0);
    if (wlen <= 0) return std::string();
    std::wstring wide(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(936, 0, s.c_str(), static_cast<int>(s.size()),
                        &wide[0], wlen);
    return wideToUtf8(wide);
}

std::string utf8ToGbk(const std::string& s) {
    const std::wstring wide = utf8ToWide(s);
    if (wide.empty()) return std::string();
    const int len = WideCharToMultiByte(936, 0, wide.c_str(),
                                        static_cast<int>(wide.size()), nullptr, 0,
                                        nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(936, 0, wide.c_str(), static_cast<int>(wide.size()),
                        &out[0], len, nullptr, nullptr);
    return out;
}

std::string trim(const std::string& s) {
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(begin, end - begin);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string formatTime(const char* fmt) {
    if (fmt == nullptr) return std::string();
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    if (localtime_s(&local, &now) != 0) return std::string();
    char buf[256] = {0};
    const size_t n = std::strftime(buf, sizeof(buf), fmt, &local);
    return std::string(buf, n);
}

std::string uniqueId() {
    static std::atomic<unsigned long long> counter{0};
    const auto stamp = static_cast<unsigned long long>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    static std::mt19937_64 generator(
        std::random_device{}() ^
        static_cast<unsigned long long>(
            std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    const unsigned long long random = generator();
    const unsigned long long sequence = ++counter;

    std::ostringstream os;
    os << std::hex << std::nouppercase << stamp << '-' << random << '-' << sequence;
    return os.str();
}

bool isValidUtf8(const std::string& s) {
    return isStrictUtf8Data(s.data(), static_cast<int>(s.size()));
}

StreamDecoder::StreamDecoder(std::string encoding) : encoding_(std::move(encoding)) {
    if (encoding_ != "gbk" && encoding_ != "auto") encoding_ = "utf-8";
    useGbk_ = (encoding_ == "gbk");
    decided_ = useGbk_;
}

std::string StreamDecoder::decode(const std::string& raw) {
    if (raw.empty()) return std::string();

    std::string combined = carry_;
    combined += raw;
    carry_.clear();

    // Decide the encoding first: a tail byte that is incomplete in UTF-8 may
    // be the valid lead of a GBK pair, so tail handling depends on this choice.
    bool useGbk = useGbk_ || encoding_ == "gbk";
    if (!useGbk) {
        const size_t probeTrail = incompleteUtf8Tail(combined);
        const size_t headLen = combined.size() - probeTrail;
        const bool invalidUtf8 = headLen > 0 &&
            !isStrictUtf8Data(combined.data(), static_cast<int>(headLen));
        if (encoding_ == "auto") {
            if (!decided_) {
                useGbk_ = invalidUtf8;
                decided_ = true;
            }
            useGbk = useGbk_;
        } else if (invalidUtf8) {
            // Configured as UTF-8 but the peer actually sent GBK: switch to
            // CP936 instead of rendering a row of replacement characters.
            useGbk_ = true;
            useGbk = true;
        }
    }

    if (useGbk) {
        const size_t trail = incompleteGbkTail(combined);
        if (trail > 0) {
            carry_ = combined.substr(combined.size() - trail);
            combined.resize(combined.size() - trail);
        }
        if (combined.empty()) return std::string();
        return gbkBytesToUtf8(combined.data(), static_cast<int>(combined.size()));
    }

    const size_t trail = incompleteUtf8Tail(combined);
    if (trail > 0) {
        carry_ = combined.substr(combined.size() - trail);
        combined.resize(combined.size() - trail);
    }
    if (combined.empty()) return std::string();
    return sanitizeUtf8(combined);
}

std::string StreamDecoder::flush() {
    if (carry_.empty()) return std::string();
    std::string tail = carry_;
    carry_.clear();
    if (useGbk_) return gbkBytesToUtf8(tail.data(), static_cast<int>(tail.size()));
    return sanitizeUtf8(tail);
}

bool StreamDecoder::prefersGbk() const {
    return encoding_ == "gbk" || useGbk_;
}

std::string encodeForSession(const std::string& utf8,
                             const std::string& encoding,
                             bool preferGbk) {
    if (utf8.empty()) return std::string();
    if (encoding == "gbk" || preferGbk) {
        const std::string gbk = utf8ToGbk(utf8);
        return gbk.empty() ? utf8 : gbk;
    }
    return utf8;
}

std::string Utf16Input::feed(unsigned int codeUnit) {
    const std::string replacement = "\xEF\xBF\xBD";
    auto isHigh = [](unsigned int c) { return c >= 0xD800 && c <= 0xDBFF; };
    auto isLow  = [](unsigned int c) { return c >= 0xDC00 && c <= 0xDFFF; };

    if (high_ != 0) {
        const unsigned int high = high_;
        high_ = 0;
        if (isLow(codeUnit)) {
            std::wstring pair;
            pair.push_back(static_cast<wchar_t>(high));
            pair.push_back(static_cast<wchar_t>(codeUnit));
            const std::string out = wideToUtf8(pair);
            return out.empty() ? replacement : out;
        }
        std::string out = replacement; // unpaired high surrogate
        if (isHigh(codeUnit)) { high_ = codeUnit; return out; }
        if (isLow(codeUnit)) return out + replacement;
        out += wideToUtf8(std::wstring(1, static_cast<wchar_t>(codeUnit)));
        return out;
    }
    if (isHigh(codeUnit)) { high_ = codeUnit; return std::string(); }
    if (isLow(codeUnit)) return replacement;
    return wideToUtf8(std::wstring(1, static_cast<wchar_t>(codeUnit)));
}

} // namespace tx
