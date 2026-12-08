#pragma once

#include <string>

namespace tx {

std::string base64Encode(const std::string& in);
std::string base64Decode(const std::string& in);

// Windows DPAPI (CryptProtectData) with a fixed application entropy.
// Returns base64-encoded protected blob, or an empty string on failure.
std::string encryptSecret(const std::string& plain);

// Reverses encryptSecret. Returns an empty string on any error.
std::string decryptSecret(const std::string& cipher);

} // namespace tx
