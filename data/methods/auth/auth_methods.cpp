#include "auth_methods.hpp"

#include <sqlite3.h>
#include <cstring>

namespace split::data {
namespace {

class Stmt {
public:
    Stmt(sqlite3* db, const char* sql) {
        if (db && sql) {
            sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr);
        }
    }
    ~Stmt() {
        if (stmt_) {
            sqlite3_finalize(stmt_);
        }
    }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;

    bool valid() const noexcept { return stmt_ != nullptr; }
    sqlite3_stmt* get() const noexcept { return stmt_; }

    bool bindText(int idx, const std::string& val) {
        return sqlite3_bind_text(stmt_, idx, val.c_str(),
                                 static_cast<int>(val.size()), SQLITE_TRANSIENT) == SQLITE_OK;
    }

    bool bindInt64(int idx, int64_t val) {
        return sqlite3_bind_int64(stmt_, idx, val) == SQLITE_OK;
    }

    int step() { return sqlite3_step(stmt_); }

    int64_t colInt64(int col) const { return sqlite3_column_int64(stmt_, col); }

    std::string colText(int col) const {
        const unsigned char* txt = sqlite3_column_text(stmt_, col);
        return txt ? reinterpret_cast<const char*>(txt) : std::string{};
    }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

}  // namespace

bool setUserPasswordHash(sqlite3* db, int64_t user_id, const std::string& password_hash) {
    if (!db || user_id <= 0 || password_hash.empty()) {
        return false;
    }
    Stmt stmt(db, "UPDATE users SET password_hash = ?1 WHERE id = ?2;");
    if (!stmt.valid() || !stmt.bindText(1, password_hash) || !stmt.bindInt64(2, user_id)) {
        return false;
    }
    return stmt.step() == SQLITE_DONE && sqlite3_changes(db) == 1;
}

std::optional<AuthRecord> getAuthByLogin(sqlite3* db, const std::string& login) {
    if (!db || login.empty()) {
        return std::nullopt;
    }
    Stmt stmt(db,
              "SELECT id, username, email, password_hash "
              "FROM users WHERE username = ?1 OR email = ?1 LIMIT 1;");
    if (!stmt.valid() || !stmt.bindText(1, login)) {
        return std::nullopt;
    }
    if (stmt.step() != SQLITE_ROW) {
        return std::nullopt;
    }
    AuthRecord rec;
    rec.user_id = stmt.colInt64(0);
    rec.username = stmt.colText(1);
    rec.email = stmt.colText(2);
    rec.password_hash = stmt.colText(3);
    return rec;
}

bool createSession(sqlite3* db, const std::string& token, int64_t user_id, int64_t expires_at) {
    if (!db || token.empty() || user_id <= 0) {
        return false;
    }
    Stmt stmt(db, "INSERT INTO sessions (token, user_id, expires_at) VALUES (?1, ?2, ?3);");
    if (!stmt.valid() || !stmt.bindText(1, token) ||
        !stmt.bindInt64(2, user_id) || !stmt.bindInt64(3, expires_at)) {
        return false;
    }
    return stmt.step() == SQLITE_DONE;
}

std::optional<int64_t> getUserIdBySessionToken(sqlite3* db,
                                               const std::string& token,
                                               int64_t now_ts) {
    if (!db || token.empty()) {
        return std::nullopt;
    }
    Stmt stmt(db,
              "SELECT user_id FROM sessions "
              "WHERE token = ?1 AND expires_at > ?2 LIMIT 1;");
    if (!stmt.valid() || !stmt.bindText(1, token) || !stmt.bindInt64(2, now_ts)) {
        return std::nullopt;
    }
    if (stmt.step() != SQLITE_ROW) {
        return std::nullopt;
    }
    return stmt.colInt64(0);
}

bool deleteSession(sqlite3* db, const std::string& token) {
    if (!db || token.empty()) {
        return false;
    }
    Stmt stmt(db, "DELETE FROM sessions WHERE token = ?1;");
    if (!stmt.valid() || !stmt.bindText(1, token)) {
        return false;
    }
    return stmt.step() == SQLITE_DONE;
}

// ---- Email verification ----

bool ensureAuthSchema(sqlite3* db) {
    if (!db) {
        return false;
    }
    bool has_column = false;
    {
        Stmt stmt(db, "PRAGMA table_info(users);");
        if (!stmt.valid()) {
            return false;
        }
        while (stmt.step() == SQLITE_ROW) {
            if (stmt.colText(1) == "email_verified") {
                has_column = true;
            }
        }
    }
    if (!has_column) {
        char* err = nullptr;
        int rc = sqlite3_exec(db,
                              "ALTER TABLE users ADD COLUMN email_verified INTEGER NOT NULL DEFAULT 1;",
                              nullptr, nullptr, &err);
        sqlite3_free(err);
        if (rc != SQLITE_OK) {
            return false;
        }
    }
    char* err = nullptr;
    int rc = sqlite3_exec(db,
                          "CREATE TABLE IF NOT EXISTS email_verifications ("
                          " user_id INTEGER PRIMARY KEY,"
                          " code_hash TEXT NOT NULL,"
                          " expires_at INTEGER NOT NULL,"
                          " attempts INTEGER NOT NULL DEFAULT 0,"
                          " last_sent_at INTEGER NOT NULL,"
                          " FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE);",
                          nullptr, nullptr, &err);
    sqlite3_free(err);
    return rc == SQLITE_OK;
}

bool setEmailVerified(sqlite3* db, int64_t user_id, bool verified) {
    if (!db || user_id <= 0) {
        return false;
    }
    Stmt stmt(db, "UPDATE users SET email_verified = ?1 WHERE id = ?2;");
    if (!stmt.valid() || !stmt.bindInt64(1, verified ? 1 : 0) || !stmt.bindInt64(2, user_id)) {
        return false;
    }
    return stmt.step() == SQLITE_DONE && sqlite3_changes(db) == 1;
}

std::optional<bool> isEmailVerified(sqlite3* db, int64_t user_id) {
    if (!db || user_id <= 0) {
        return std::nullopt;
    }
    Stmt stmt(db, "SELECT email_verified FROM users WHERE id = ?1;");
    if (!stmt.valid() || !stmt.bindInt64(1, user_id) || stmt.step() != SQLITE_ROW) {
        return std::nullopt;
    }
    return stmt.colInt64(0) != 0;
}

std::optional<EmailCodeRecord> getEmailCode(sqlite3* db, int64_t user_id) {
    if (!db || user_id <= 0) {
        return std::nullopt;
    }
    Stmt stmt(db,
              "SELECT code_hash, expires_at, attempts, last_sent_at "
              "FROM email_verifications WHERE user_id = ?1;");
    if (!stmt.valid() || !stmt.bindInt64(1, user_id) || stmt.step() != SQLITE_ROW) {
        return std::nullopt;
    }
    EmailCodeRecord rec;
    rec.code_hash = stmt.colText(0);
    rec.expires_at = stmt.colInt64(1);
    rec.attempts = stmt.colInt64(2);
    rec.last_sent_at = stmt.colInt64(3);
    return rec;
}

bool upsertEmailCode(sqlite3* db, int64_t user_id, const std::string& code_hash,
                     int64_t expires_at, int64_t sent_at) {
    if (!db || user_id <= 0 || code_hash.empty()) {
        return false;
    }
    Stmt stmt(db,
              "INSERT INTO email_verifications (user_id, code_hash, expires_at, attempts, last_sent_at) "
              "VALUES (?1, ?2, ?3, 0, ?4) "
              "ON CONFLICT(user_id) DO UPDATE SET code_hash = excluded.code_hash, "
              "expires_at = excluded.expires_at, attempts = 0, last_sent_at = excluded.last_sent_at;");
    if (!stmt.valid() || !stmt.bindInt64(1, user_id) || !stmt.bindText(2, code_hash) ||
        !stmt.bindInt64(3, expires_at) || !stmt.bindInt64(4, sent_at)) {
        return false;
    }
    return stmt.step() == SQLITE_DONE;
}

bool incrementEmailCodeAttempts(sqlite3* db, int64_t user_id) {
    if (!db || user_id <= 0) {
        return false;
    }
    Stmt stmt(db, "UPDATE email_verifications SET attempts = attempts + 1 WHERE user_id = ?1;");
    if (!stmt.valid() || !stmt.bindInt64(1, user_id)) {
        return false;
    }
    return stmt.step() == SQLITE_DONE;
}

bool deleteEmailCode(sqlite3* db, int64_t user_id) {
    if (!db || user_id <= 0) {
        return false;
    }
    Stmt stmt(db, "DELETE FROM email_verifications WHERE user_id = ?1;");
    if (!stmt.valid() || !stmt.bindInt64(1, user_id)) {
        return false;
    }
    return stmt.step() == SQLITE_DONE;
}

}  // namespace split::data