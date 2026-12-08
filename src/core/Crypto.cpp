#include "Crypto.h"

#include <windows.h>
#include <wincrypt.h>

namespace tx {
namespace {

const char kAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Fixed entropy so that only TermX can unprotect the stored secrets.
const char kEntropy[] = "TermX-Secret-Entropy-v1";

int base64Value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

DATA_BLOB entropyBlob() {
    DATA_BLOB blob;
    blob.cbData = static_cast<DWORD>(sizeof(kEntropy) - 1);
    blob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy));
    return blob;
}

} // namespace

std::string base64Encode(const std::string& in) {
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);

    size_t i = 0;
    for (; i + 3 <= in.size(); i += 3) {
        const unsigned int n = (static_cast<unsigned char>(in[i]) << 16) |
                               (static_cast<unsigned char>(in[i + 1]) << 8) |
                               static_cast<unsigned char>(in[i + 2]);
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
        out.push_back(kAlphabet[(n >> 6) & 63]);
        out.push_back(kAlphabet[n & 63]);
    }

    const size_t remaining = in.size() - i;
    if (remaining == 1) {
        const unsigned int n = static_cast<unsigned char>(in[i]) << 16;
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
        out += "==";
    } else if (remaining == 2) {
        const unsigned int n = (static_cast<unsigned char>(in[i]) << 16) |
                               (static_cast<unsigned char>(in[i + 1]) << 8);
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
        out.push_back(kAlphabet[(n >> 6) & 63]);
        out.push_back('=');
    }
    return out;
}

std::string base64Decode(const std::string& in) {
    std::string out;
    out.reserve(in.size() * 3 / 4);

    unsigned int value = 0;
    int bits = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        const int digit = base64Value(c);
        if (digit < 0) continue; // skip whitespace / stray characters
        value = (value << 6) | static_cast<unsigned int>(digit);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<char>((value >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

std::string encryptSecret(const std::string& plain) {
    DATA_BLOB input;
    input.cbData = static_cast<DWORD>(plain.size());
    input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));

    DATA_BLOB output;
    output.cbData = 0;
    output.pbData = nullptr;

    DATA_BLOB entropy = entropyBlob();
    if (!CryptProtectData(&input, L"TermX secret", &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return std::string();
    }

    std::string encoded;
    if (output.pbData != nullptr) {
        encoded = base64Encode(
            std::string(reinterpret_cast<char*>(output.pbData), output.cbData));
        LocalFree(output.pbData);
    }
    return encoded;
}

std::string decryptSecret(const std::string& cipher) {
    const std::string raw = base64Decode(cipher);
    if (raw.empty()) return std::string();

    DATA_BLOB input;
    input.cbData = static_cast<DWORD>(raw.size());
    input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(raw.data()));

    DATA_BLOB output;
    output.cbData = 0;
    output.pbData = nullptr;

    DATA_BLOB entropy = entropyBlob();
    if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return std::string();
    }

    std::string plain;
    if (output.pbData != nullptr) {
        plain.assign(reinterpret_cast<char*>(output.pbData), output.cbData);
        LocalFree(output.pbData);
    }
    return plain;
}

} // namespace tx
