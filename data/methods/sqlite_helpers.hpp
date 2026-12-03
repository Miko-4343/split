#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>

namespace split::data::detail {

class Stmt {
public:
    Stmt(sqlite3* db, const char* sql);
    ~Stmt();

    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;

    Stmt(Stmt&& other) noexcept;
    Stmt& operator=(Stmt&& other) noexcept;

    sqlite3_stmt* get() const noexcept { return stmt_; }
    explicit operator bool() const noexcept { return stmt_ != nullptr; }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(sqlite3* db);
    ~Transaction();

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    bool active() const noexcept { return active_; }
    bool commit();

private:
    sqlite3* db_ = nullptr;
    bool active_ = false;
    bool committed_ = false;
};

std::string colText(sqlite3_stmt* stmt, int col);
bool bindText(sqlite3_stmt* stmt, int idx, const std::string& value);

bool bindOptionalId(sqlite3_stmt* stmt, int idx, std::optional<int64_t> val);
std::optional<int64_t> colOptionalId(sqlite3_stmt* stmt, int col);

bool userExistsRow(sqlite3* db, int64_t user_id);
bool groupExistsRow(sqlite3* db, int64_t group_id);
bool isGroupMemberRow(sqlite3* db, int64_t group_id, int64_t user_id);


bool configureDatabase(sqlite3* db);
}  // namespace split::data::detail
