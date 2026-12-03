#include "group_methods.hpp"
#include "../sqlite_helpers.hpp"

#include <string>
#include <vector>

namespace split::data {
namespace {

using detail::Stmt;
using detail::Transaction;
using detail::bindText;
using detail::colText;


Group mapGroupRow(sqlite3_stmt* stmt) {
    Group g;
    g.id = sqlite3_column_int64(stmt, 0);
    g.name = colText(stmt, 1);
    g.created_at = sqlite3_column_int64(stmt, 2);
    return g;
}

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

}  // namespace

std::optional<int64_t> createGroup(sqlite3* db,
                                   const std::string& name,
                                   std::optional<int64_t> creator_user_id) {
    if (name.empty()) {
        return std::nullopt;
    }

    Transaction tx(db);
    if (!tx.active()) {
        return std::nullopt;
    }

    constexpr const char* insert_group_sql = "INSERT INTO groups (name) VALUES (?);";
    Stmt stmt(db, insert_group_sql);
    if (!stmt || !bindText(stmt.get(), 1, name) || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return std::nullopt;
    }

    const int64_t group_id = sqlite3_last_insert_rowid(db);

    if (creator_user_id.has_value()) {
        if (!addGroupMember(db, group_id, *creator_user_id)) {
            return std::nullopt;  // Transaction destructor rolls back the group insert
        }
    }

    if (!tx.commit()) {
        return std::nullopt;
    }

    return group_id;
}

bool renameGroup(sqlite3* db, int64_t group_id, const std::string& new_name) {
    if (new_name.empty()) {
        return false;
    }

    constexpr const char* sql = "UPDATE groups SET name = ? WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, new_name) ||
        sqlite3_bind_int64(stmt.get(), 2, group_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool deleteGroup(sqlite3* db, int64_t group_id) {
    constexpr const char* sql = "DELETE FROM groups WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

std::optional<Group> getGroupById(sqlite3* db, int64_t group_id) {
    constexpr const char* sql = "SELECT id, name, created_at FROM groups WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return std::nullopt;
    }
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        return mapGroupRow(stmt.get());
    }
    return std::nullopt;
}

bool groupExists(sqlite3* db, int64_t group_id) {
    constexpr const char* sql = "SELECT 1 FROM groups WHERE id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

bool addGroupMember(sqlite3* db, int64_t group_id, int64_t user_id) {
    constexpr const char* sql = "INSERT INTO group_members (group_id, user_id) VALUES (?, ?);";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

bool removeGroupMember(sqlite3* db, int64_t group_id, int64_t user_id) {
    constexpr const char* sql = "DELETE FROM group_members WHERE group_id = ? AND user_id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool isGroupMember(sqlite3* db, int64_t group_id, int64_t user_id) {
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

int64_t getGroupMemberCount(sqlite3* db, int64_t group_id) {
    constexpr const char* sql = "SELECT COUNT(*) FROM group_members WHERE group_id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return 0;
    }
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        return sqlite3_column_int64(stmt.get(), 0);
    }
    return 0;
}

std::vector<User> listGroupMembers(sqlite3* db, int64_t group_id) {
    std::vector<User> members;
    constexpr const char* sql =
        "SELECT u.id, u.username, u.email, u.photo_url, u.bio, u.created_at "
        "FROM users u "
        "INNER JOIN group_members gm ON gm.user_id = u.id "
        "WHERE gm.group_id = ? "
        "ORDER BY gm.joined_at ASC, u.id ASC;";

    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return members;
    }

    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        members.push_back(mapUserRow(stmt.get()));
    }
    return members;
}

std::vector<Group> listUserGroups(sqlite3* db, int64_t user_id) {
    std::vector<Group> groups;
    constexpr const char* sql =
        "SELECT g.id, g.name, g.created_at "
        "FROM groups g "
        "INNER JOIN group_members gm ON gm.group_id = g.id "
        "WHERE gm.user_id = ? "
        "ORDER BY gm.joined_at DESC, g.id DESC;";

    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK) {
        return groups;
    }

    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        groups.push_back(mapGroupRow(stmt.get()));
    }
    return groups;
}

}  // namespace split::data