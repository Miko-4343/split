#include "friend_methods.hpp"
#include "../sqlite_helpers.hpp"

#include <utility>

namespace split::data {
namespace {

using detail::Stmt;
using detail::colText;
using detail::userExistsRow;

std::pair<int64_t, int64_t> canonicalPair(int64_t a, int64_t b) {
    return (a < b) ? std::make_pair(a, b) : std::make_pair(b, a);
}

}  // namespace

bool addFriendship(sqlite3* db, int64_t user_a_id, int64_t user_b_id) {
    if (user_a_id <= 0 || user_b_id <= 0 || user_a_id == user_b_id) {
        return false;
    }
    if (!userExistsRow(db, user_a_id) || !userExistsRow(db, user_b_id)) {
        return false;
    }

    const auto [low_id, high_id] = canonicalPair(user_a_id, user_b_id);
    constexpr const char* sql =
        "INSERT INTO friendships (user_low_id, user_high_id) VALUES (?, ?);";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, low_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, high_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

bool removeFriendship(sqlite3* db, int64_t user_a_id, int64_t user_b_id) {
    if (user_a_id <= 0 || user_b_id <= 0 || user_a_id == user_b_id) {
        return false;
    }

    const auto [low_id, high_id] = canonicalPair(user_a_id, user_b_id);
    constexpr const char* sql =
        "DELETE FROM friendships WHERE user_low_id = ? AND user_high_id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, low_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, high_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool areFriends(sqlite3* db, int64_t user_a_id, int64_t user_b_id) {
    if (user_a_id <= 0 || user_b_id <= 0 || user_a_id == user_b_id) {
        return false;
    }

    const auto [low_id, high_id] = canonicalPair(user_a_id, user_b_id);
    constexpr const char* sql =
        "SELECT 1 FROM friendships WHERE user_low_id = ? AND user_high_id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, low_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, high_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

std::vector<User> listFriendsForUser(sqlite3* db, int64_t user_id) {
    std::vector<User> friends;
    constexpr const char* sql =
        "SELECT u.id, u.username, u.email, u.photo_url, u.bio, u.created_at "
        "FROM friendships f "
        "INNER JOIN users u ON u.id = CASE WHEN f.user_low_id = ? THEN f.user_high_id ELSE f.user_low_id END "
        "WHERE f.user_low_id = ? OR f.user_high_id = ? "
        "ORDER BY u.username ASC, u.id ASC;";

    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 3, user_id) != SQLITE_OK) {
        return friends;
    }

    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        User u;
        u.id = sqlite3_column_int64(stmt.get(), 0);
        u.username = colText(stmt.get(), 1);
        u.email = colText(stmt.get(), 2);
        u.photo_url = colText(stmt.get(), 3);
        u.bio = colText(stmt.get(), 4);
        u.created_at = sqlite3_column_int64(stmt.get(), 5);
        friends.push_back(std::move(u));
    }
    return friends;
}

}  // namespace split::data