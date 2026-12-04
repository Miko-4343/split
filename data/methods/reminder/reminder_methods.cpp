#include "reminder_methods.hpp"
#include "../sqlite_helpers.hpp"

namespace split::data {
namespace {
using detail::Stmt;
using detail::bindText;
using detail::colText;
}  // namespace

std::optional<int64_t> createReminder(sqlite3* db, int64_t from_user_id, int64_t to_user_id,
                                      int64_t amount_cents, const std::string& note) {
    if (!db || from_user_id <= 0 || to_user_id <= 0 || amount_cents < 0) {
        return std::nullopt;
    }
    Stmt stmt(db,
              "INSERT INTO reminders (from_user_id, to_user_id, amount_cents, note) "
              "VALUES (?, ?, ?, ?);");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, from_user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, to_user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 3, amount_cents) != SQLITE_OK ||
        !bindText(stmt.get(), 4, note)) {
        return std::nullopt;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return std::nullopt;
    }
    return sqlite3_last_insert_rowid(db);
}

std::optional<int64_t> lastReminderAt(sqlite3* db, int64_t from_user_id, int64_t to_user_id) {
    if (!db) {
        return std::nullopt;
    }
    Stmt stmt(db,
              "SELECT MAX(created_at) FROM reminders WHERE from_user_id = ? AND to_user_id = ?;");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, from_user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, to_user_id) != SQLITE_OK ||
        sqlite3_step(stmt.get()) != SQLITE_ROW ||
        sqlite3_column_type(stmt.get(), 0) == SQLITE_NULL) {
        return std::nullopt;
    }
    return sqlite3_column_int64(stmt.get(), 0);
}

std::vector<Reminder> listRecentRemindersTo(sqlite3* db, int64_t to_user_id, int64_t since_ts) {
    std::vector<Reminder> out;
    if (!db) {
        return out;
    }
    // Newest reminder per sender: the row whose id is the max for that sender.
    Stmt stmt(db,
              "SELECT r.id, r.from_user_id, u.username, r.to_user_id, r.amount_cents, r.note, r.created_at "
              "FROM reminders r JOIN users u ON u.id = r.from_user_id "
              "WHERE r.to_user_id = ? AND r.created_at >= ? AND r.id = ("
              "  SELECT MAX(r2.id) FROM reminders r2 "
              "  WHERE r2.to_user_id = r.to_user_id AND r2.from_user_id = r.from_user_id) "
              "ORDER BY r.created_at DESC, r.id DESC;");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, to_user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, since_ts) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        Reminder r;
        r.id = sqlite3_column_int64(stmt.get(), 0);
        r.from_user_id = sqlite3_column_int64(stmt.get(), 1);
        r.from_username = colText(stmt.get(), 2);
        r.to_user_id = sqlite3_column_int64(stmt.get(), 3);
        r.amount_cents = sqlite3_column_int64(stmt.get(), 4);
        r.note = colText(stmt.get(), 5);
        r.created_at = sqlite3_column_int64(stmt.get(), 6);
        out.push_back(std::move(r));
    }
    return out;
}

bool usersShareGroup(sqlite3* db, int64_t user_a_id, int64_t user_b_id) {
    if (!db) {
        return false;
    }
    Stmt stmt(db,
              "SELECT 1 FROM group_members a JOIN group_members b ON a.group_id = b.group_id "
              "WHERE a.user_id = ? AND b.user_id = ? LIMIT 1;");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_a_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_b_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

}  // namespace split::data
