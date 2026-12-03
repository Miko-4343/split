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

}  // namespace split::data