#include "notification_methods.hpp"
#include "../sqlite_helpers.hpp"

namespace split::data {
namespace {
using detail::Stmt;
using detail::bindText;
using detail::colText;

bool bindOptionalId(sqlite3_stmt* stmt, int idx, std::optional<int64_t> v) {
    return v ? sqlite3_bind_int64(stmt, idx, *v) == SQLITE_OK : sqlite3_bind_null(stmt, idx) == SQLITE_OK;
}

std::optional<int64_t> colOptional(sqlite3_stmt* stmt, int col) {
    if (sqlite3_column_type(stmt, col) == SQLITE_NULL) return std::nullopt;
    return sqlite3_column_int64(stmt, col);
}
}  // namespace

std::optional<int64_t> createNotification(sqlite3* db, int64_t user_id, int64_t actor_id,
                                          const std::string& kind, std::optional<int64_t> group_id,
                                          std::optional<int64_t> bill_id, int64_t amount_cents,
                                          const std::string& note) {
    if (!db || user_id <= 0 || actor_id <= 0 || user_id == actor_id || kind.empty()) {
        return std::nullopt;
    }
    Stmt stmt(db,
              "INSERT INTO notifications (user_id, actor_id, kind, group_id, bill_id, amount_cents, note) "
              "VALUES (?, ?, ?, ?, ?, ?, ?);");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, actor_id) != SQLITE_OK ||
        !bindText(stmt.get(), 3, kind) ||
        !bindOptionalId(stmt.get(), 4, group_id) ||
        !bindOptionalId(stmt.get(), 5, bill_id) ||
        sqlite3_bind_int64(stmt.get(), 6, amount_cents) != SQLITE_OK ||
        !bindText(stmt.get(), 7, note) ||
        sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return std::nullopt;
    }
    return sqlite3_last_insert_rowid(db);
}

std::optional<int64_t> findRecentNotification(sqlite3* db, int64_t user_id, int64_t actor_id,
                                              const std::string& kind,
                                              std::optional<int64_t> bill_id, int64_t since_ts) {
    if (!db) return std::nullopt;
    Stmt stmt(db,
              "SELECT id FROM notifications WHERE user_id = ? AND actor_id = ? AND kind = ? "
              "AND (? IS NULL OR bill_id = ?) AND created_at >= ? ORDER BY id DESC LIMIT 1;");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, actor_id) != SQLITE_OK ||
        !bindText(stmt.get(), 3, kind) ||
        !bindOptionalId(stmt.get(), 4, bill_id) ||
        !bindOptionalId(stmt.get(), 5, bill_id) ||
        sqlite3_bind_int64(stmt.get(), 6, since_ts) != SQLITE_OK ||
        sqlite3_step(stmt.get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    return sqlite3_column_int64(stmt.get(), 0);
}

bool bumpNotification(sqlite3* db, int64_t id, int64_t amount_cents, bool add) {
    if (!db) return false;
    Stmt stmt(db, add
                      ? "UPDATE notifications SET amount_cents = amount_cents + ?, created_at = unixepoch(), read_at = NULL WHERE id = ?;"
                      : "UPDATE notifications SET amount_cents = ?, created_at = unixepoch(), read_at = NULL WHERE id = ?;");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, amount_cents) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

std::vector<Notification> listNotifications(sqlite3* db, int64_t user_id, int64_t limit) {
    std::vector<Notification> out;
    if (!db) return out;
    Stmt stmt(db,
              "SELECT n.id, n.user_id, n.actor_id, COALESCE(u.username, ''), n.kind, n.group_id, "
              "       COALESCE(g.name, ''), n.bill_id, COALESCE(b.note, ''), n.amount_cents, n.note, "
              "       n.created_at, n.read_at IS NOT NULL "
              "FROM notifications n "
              "LEFT JOIN users u ON u.id = n.actor_id "
              "LEFT JOIN groups g ON g.id = n.group_id "
              "LEFT JOIN bills b ON b.id = n.bill_id "
              "WHERE n.user_id = ? ORDER BY n.created_at DESC, n.id DESC LIMIT ?;");
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, limit) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        Notification n;
        n.id = sqlite3_column_int64(stmt.get(), 0);
        n.user_id = sqlite3_column_int64(stmt.get(), 1);
        n.actor_id = sqlite3_column_int64(stmt.get(), 2);
        n.actor_username = colText(stmt.get(), 3);
        n.kind = colText(stmt.get(), 4);
        n.group_id = colOptional(stmt.get(), 5);
        n.group_name = colText(stmt.get(), 6);
        n.bill_id = colOptional(stmt.get(), 7);
        n.bill_note = colText(stmt.get(), 8);
        n.amount_cents = sqlite3_column_int64(stmt.get(), 9);
        n.note = colText(stmt.get(), 10);
        n.created_at = sqlite3_column_int64(stmt.get(), 11);
        n.read = sqlite3_column_int64(stmt.get(), 12) != 0;
        out.push_back(std::move(n));
    }
    return out;
}

int64_t countUnreadNotifications(sqlite3* db, int64_t user_id) {
    if (!db) return 0;
    Stmt stmt(db, "SELECT COUNT(*) FROM notifications WHERE user_id = ? AND read_at IS NULL;");
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_step(stmt.get()) != SQLITE_ROW) {
        return 0;
    }
    return sqlite3_column_int64(stmt.get(), 0);
}

bool markNotificationsRead(sqlite3* db, int64_t user_id) {
    if (!db) return false;
    Stmt stmt(db, "UPDATE notifications SET read_at = unixepoch() WHERE user_id = ? AND read_at IS NULL;");
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK) return false;
    return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

}  // namespace split::data
