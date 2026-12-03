#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>

namespace split::data {

struct AuthRecord {
    int64_t user_id = 0;
    std::string username;
    std::string email;
    std::string password_hash;
};

bool setUserPasswordHash(sqlite3* db, int64_t user_id, const std::string& password_hash);
std::optional<AuthRecord> getAuthByLogin(sqlite3* db, const std::string& login);

bool createSession(sqlite3* db, const std::string& token, int64_t user_id, int64_t expires_at);
std::optional<int64_t> getUserIdBySessionToken(sqlite3* db, const std::string& token, int64_t now_ts);
bool deleteSession(sqlite3* db, const std::string& token);

}  // namespace split::data