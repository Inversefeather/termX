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

// Strict UTF-8 check (rejects overlong forms, surrogates and stray bytes).
bool isValidUtf8(const std::string& s);

// Incremental decoder for a remote byte stream. Socket reads routinely split
// in the middle of a multi-byte character: converting each chunk on its own
// turns Chinese text into '?' artefacts and can drop the trailing byte. This
// keeps the incomplete tail and carries it into the next chunk, so output is
// neither garbled nor lost.
//
// encoding: "utf-8" (default, falls back to GBK when bytes are not UTF-8),
//           "gbk"   (always CP936), "auto" (decide once from the first chunk).
class StreamDecoder {
public:
    explicit StreamDecoder(std::string encoding = "utf-8");

    std::string decode(const std::string& raw);
    // Emit any retained tail at end of stream (U+FFFD when incomplete).
    std::string flush();

    bool prefersGbk() const;
    const std::string& encoding() const { return encoding_; }

private:
    std::string encoding_;
    std::string carry_;
    bool decided_ = false;
    bool useGbk_ = false;
};

// Encode UTF-8 keyboard input into the byte format the remote expects.
std::string encodeForSession(const std::string& utf8,
                             const std::string& encoding,
                             bool preferGbk = false);

// WM_CHAR arrives one UTF-16 code unit at a time. This joins high/low
// surrogate pairs (emoji and other supplementary characters) into one valid
// UTF-8 sequence instead of emitting two invalid halves.
class Utf16Input {
public:
    std::string feed(unsigned int codeUnit);
    void reset() { high_ = 0; }

private:
    unsigned int high_ = 0;
};

} // namespace tx
