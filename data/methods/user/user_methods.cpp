#include "user_methods.hpp"
#include "../sqlite_helpers.hpp"

#include <string>
#include <vector>


namespace split::data {
namespace {

using detail::Stmt;
using detail::Transaction;
using detail::bindText;
using detail::colText;

User mapUserRow(sqlite3_stmt* stmt) {
    User u;
    u.id = sqlite3_column_int64(stmt, 0);
    u.username = colText(stmt, 1);
    u.email = colText(stmt, 2);
    u.photo_url = colText(stmt, 3);
    u.bio = colText(stmt, 4);
    u.created_at = sqlite3_column_int64(stmt, 5);
    return u;
}



std::optional<User> fetchSingleUser(sqlite3* db, const char* sql, auto bind_fn) {
    Stmt stmt(db, sql);
    if (!stmt || !bind_fn(stmt.get())) {
        return std::nullopt;
    }
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        return mapUserRow(stmt.get());
    }
    return std::nullopt;
}

}  // namespace

std::optional<int64_t> createUser(sqlite3* db,
                                  const std::string& username,
                                  const std::string& email,
                                  const std::string& photo_url,
                                  const std::string& bio) {
    constexpr const char* sql =
        "INSERT INTO users (username, email, photo_url, bio) VALUES (?, ?, ?, ?);";

    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, username) ||
        !bindText(stmt.get(), 2, email) ||
        !bindText(stmt.get(), 3, photo_url) ||
        !bindText(stmt.get(), 4, bio)) {
        return std::nullopt;
    }

    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return std::nullopt;
    }

    return sqlite3_last_insert_rowid(db);
}

bool updateUsername(sqlite3* db, int64_t user_id, const std::string& new_username) {
    constexpr const char* sql = "UPDATE users SET username = ? WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, new_username) ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool updateEmail(sqlite3* db, int64_t user_id, const std::string& new_email) {
    constexpr const char* sql = "UPDATE users SET email = ? WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, new_email) ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool updateProfile(sqlite3* db, int64_t user_id, const std::string& photo_url, const std::string& bio) {
    constexpr const char* sql = "UPDATE users SET photo_url = ?, bio = ? WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, photo_url) ||
        !bindText(stmt.get(), 2, bio) ||
        sqlite3_bind_int64(stmt.get(), 3, user_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool deleteUser(sqlite3* db, int64_t user_id) {
    constexpr const char* sql = "DELETE FROM users WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

std::optional<User> getUserById(sqlite3* db, int64_t user_id) {
    constexpr const char* sql =
        "SELECT id, username, email, photo_url, bio, created_at FROM users WHERE id = ?;";
    return fetchSingleUser(db, sql, [user_id](sqlite3_stmt* s) {
        return sqlite3_bind_int64(s, 1, user_id) == SQLITE_OK;
    });
}

std::optional<User> getUserByUsername(sqlite3* db, const std::string& username) {
    constexpr const char* sql =
        "SELECT id, username, email, photo_url, bio, created_at FROM users WHERE username = ?;";
    return fetchSingleUser(db, sql, [&username](sqlite3_stmt* s) {
        return bindText(s, 1, username);
    });
}

std::optional<User> getUserByEmail(sqlite3* db, const std::string& email) {
    constexpr const char* sql =
        "SELECT id, username, email, photo_url, bio, created_at FROM users WHERE email = ?;";
    return fetchSingleUser(db, sql, [&email](sqlite3_stmt* s) {
        return bindText(s, 1, email);
    });
}

std::vector<User> searchUsersByUsernamePrefix(sqlite3* db, const std::string& prefix, int limit) {
    std::vector<User> users;
    if (limit <= 0) {
        return users;
    }

    constexpr const char* sql =
        "SELECT id, username, email, photo_url, bio, created_at "
        "FROM users WHERE username LIKE ? ESCAPE '\\' ORDER BY username ASC LIMIT ?;";

    std::string escaped;
    escaped.reserve(prefix.size());
    for (char c : prefix) {
        if (c == '\\' || c == '%' || c == '_') {
            escaped.push_back('\\');
        }
        escaped.push_back(c);
    }
    escaped.push_back('%');

    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, escaped) ||
        sqlite3_bind_int(stmt.get(), 2, limit) != SQLITE_OK) {
        return users;
    }

    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        users.push_back(mapUserRow(stmt.get()));
    }
    return users;
}

std::vector<User> getUsersByIds(sqlite3* db, const std::vector<int64_t>& user_ids) {
    std::vector<User> users;
    if (user_ids.empty()) {
        return users;
    }

    std::string sql = "SELECT id, username, email, photo_url, bio, created_at FROM users WHERE id IN (";
    for (size_t i = 0; i < user_ids.size(); ++i) {
        sql += (i == 0) ? "?" : ",?";
    }
    sql += ");";

    Stmt stmt(db, sql.c_str());
    if (!stmt) {
        return users;
    }

    for (size_t i = 0; i < user_ids.size(); ++i) {
        if (sqlite3_bind_int64(stmt.get(), static_cast<int>(i + 1), user_ids[i]) != SQLITE_OK) {
            return {};
        }
    }

    users.reserve(user_ids.size());
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        users.push_back(mapUserRow(stmt.get()));
    }
    return users;
}

bool userExists(sqlite3* db, int64_t user_id) {
    constexpr const char* sql = "SELECT 1 FROM users WHERE id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

bool isUsernameTaken(sqlite3* db, const std::string& username) {
    constexpr const char* sql = "SELECT 1 FROM users WHERE username = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || !bindText(stmt.get(), 1, username)) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

bool isEmailTaken(sqlite3* db, const std::string& email) {
    constexpr const char* sql = "SELECT 1 FROM users WHERE email = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || !bindText(stmt.get(), 1, email)) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

}  // namespace split::data