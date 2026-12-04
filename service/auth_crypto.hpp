#pragma once

#include <string>

namespace split::service::crypto {

std::string hashPassword(const std::string& password);
bool verifyPassword(const std::string& password, const std::string& stored_hash);
std::string generateSessionToken();

// Uniformly random decimal code, e.g. "042917" for digits = 6. Empty on failure.
std::string generateNumericCode(int digits);
// Lowercase hex SHA-256 of the input.
std::string sha256Hex(const std::string& input);
// Compares two strings without leaking where they differ through timing.
bool constantTimeEquals(const std::string& a, const std::string& b);

}  // namespace split::service::crypto