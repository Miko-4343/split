#pragma once

#include <string>

namespace split::service::crypto {

std::string hashPassword(const std::string& password);
bool verifyPassword(const std::string& password, const std::string& stored_hash);
std::string generateSessionToken();

}  // namespace split::service::crypto