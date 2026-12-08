#pragma once

#include <string>

namespace tx {

// UTF-8 <-> Windows wide character (UTF-16) conversion.
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);

// Chinese Windows code page (GBK / CP936) <-> UTF-8 conversion.
std::string gbkToUtf8(const std::string& s);
std::string utf8ToGbk(const std::string& s);

// Trim ASCII whitespace from both ends.
std::string trim(const std::string& s);

// Lowercase ASCII characters (safe for non-ASCII bytes).
std::string lower(std::string s);

// Format the current local time with strftime.
std::string formatTime(const char* fmt);

// Timestamp + random + counter based identifier.
std::string uniqueId();

} // namespace tx
