#include "sqlite_helpers.hpp"

#include <utility>

namespace split::data::detail {

Stmt::Stmt(sqlite3* db, const char* sql) {
    if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK) {
        stmt_ = nullptr;
    }
}

Stmt::~Stmt() {
    if (stmt_) {
        sqlite3_finalize(stmt_);
    }
}

Stmt::Stmt(Stmt&& other) noexcept : stmt_(std::exchange(other.stmt_, nullptr)) {}

Stmt& Stmt::operator=(Stmt&& other) noexcept {
    if (this != &other) {
        if (stmt_) {
            sqlite3_finalize(stmt_);
        }
        stmt_ = std::exchange(other.stmt_, nullptr);
    }
    return *this;
}

Transaction::Transaction(sqlite3* db) : db_(db) {
    active_ = (sqlite3_exec(db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) == SQLITE_OK);
}

Transaction::~Transaction() {
    if (active_ && !committed_) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
}

bool Transaction::commit() {
    if (!active_ || committed_) {
        return false;
    }
    committed_ = (sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK);
    return committed_;
}

std::string colText(sqlite3_stmt* stmt, int col) {
    const unsigned char* txt = sqlite3_column_text(stmt, col);
    return txt ? reinterpret_cast<const char*>(txt) : std::string{};
}

bool bindText(sqlite3_stmt* stmt, int idx, const std::string& value) {
    return sqlite3_bind_text(
               stmt, idx, value.c_str(), static_cast<int>(value.size()), SQLITE_TRANSIENT) ==
           SQLITE_OK;
}

bool bindOptionalId(sqlite3_stmt* stmt, int idx, std::optional<int64_t> val) {
    if (val.has_value()) {
        return sqlite3_bind_int64(stmt, idx, *val) == SQLITE_OK;
    }
    return sqlite3_bind_null(stmt, idx) == SQLITE_OK;
}

std::optional<int64_t> colOptionalId(sqlite3_stmt* stmt, int col) {
    if (sqlite3_column_type(stmt, col) == SQLITE_NULL) {
        return std::nullopt;
    }
    return sqlite3_column_int64(stmt, col);
}

bool userExistsRow(sqlite3* db, int64_t user_id) {
    constexpr const char* sql = "SELECT 1 FROM users WHERE id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

bool groupExistsRow(sqlite3* db, int64_t group_id) {
    constexpr const char* sql = "SELECT 1 FROM groups WHERE id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

bool isGroupMemberRow(sqlite3* db, int64_t group_id, int64_t user_id) {
    constexpr const char* sql =
        "SELECT 1 FROM group_members WHERE group_id = ? AND user_id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}


bool configureDatabase(sqlite3* db) {
    if (!db) {
        return false;
    }
    constexpr const char* pragmas =
        "PRAGMA foreign_keys = ON;"
        "PRAGMA journal_mode = WAL;"
        "PRAGMA busy_timeout = 5000;";
    char* err = nullptr;
    if (sqlite3_exec(db, pragmas, nullptr, nullptr, &err) != SQLITE_OK) {
        sqlite3_free(err);
        return false;
    }
    return true;
}


}  // namespace split::data::detail

// In sqlite_helpers.cpp
