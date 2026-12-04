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

// ---- Email verification ----

// Adds users.email_verified to databases created before it existed.
// Existing accounts count as verified. Safe to call on every start.
bool ensureAuthSchema(sqlite3* db);

bool setEmailVerified(sqlite3* db, int64_t user_id, bool verified);
std::optional<bool> isEmailVerified(sqlite3* db, int64_t user_id);

struct EmailCodeRecord {
    std::string code_hash;
    int64_t expires_at = 0;
    int64_t attempts = 0;
    int64_t last_sent_at = 0;
};

std::optional<EmailCodeRecord> getEmailCode(sqlite3* db, int64_t user_id);
// Replaces any previous code for the user and resets the attempt count.
bool upsertEmailCode(sqlite3* db, int64_t user_id, const std::string& code_hash,
                     int64_t expires_at, int64_t sent_at);
bool incrementEmailCodeAttempts(sqlite3* db, int64_t user_id);
bool deleteEmailCode(sqlite3* db, int64_t user_id);
std::optional<int64_t> getUserIdBySessionToken(sqlite3* db, const std::string& token, int64_t now_ts);
bool deleteSession(sqlite3* db, const std::string& token);

}  // namespace split::data