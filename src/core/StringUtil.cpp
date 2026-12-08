#include "StringUtil.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <random>
#include <sstream>

namespace tx {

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

} // namespace tx
