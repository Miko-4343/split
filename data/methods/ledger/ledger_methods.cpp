#include "ledger_methods.hpp"
#include "../sqlite_helpers.hpp"

#include <map>
#include <string>
#include <vector>

namespace split::data {
namespace {

using detail::Stmt;
using detail::Transaction;
using detail::bindText;
using detail::colText;
using detail::bindOptionalId;
using detail::isGroupMemberRow;
using detail::groupExistsRow;
using detail::userExistsRow;
using detail::colOptionalId;

Transfer mapTransferRow(sqlite3_stmt* stmt) {
    Transfer t;
    t.id = sqlite3_column_int64(stmt, 0);
    t.group_id = colOptionalId(stmt, 1);
    t.from_user_id = sqlite3_column_int64(stmt, 2);
    t.to_user_id = sqlite3_column_int64(stmt, 3);
    t.amount_cents = sqlite3_column_int64(stmt, 4);
    t.note = colText(stmt, 5);
    t.created_at = sqlite3_column_int64(stmt, 6);
    return t;
}

}  // namespace

std::optional<int64_t> recordTransfer(sqlite3* db,
                                    std::optional<int64_t> group_id,
                                    int64_t from_user_id,
                                    int64_t to_user_id,
                                    int64_t amount_cents,
                                    const std::string& note) {
    if (amount_cents <= 0 || from_user_id == to_user_id) {
        return std::nullopt;
    }
    if (!userExistsRow(db, from_user_id) || !userExistsRow(db, to_user_id)) {
        return std::nullopt;
    }
    if (group_id.has_value()) {
        if (!groupExistsRow(db, *group_id) ||
            !isGroupMemberRow(db, *group_id, from_user_id) ||
            !isGroupMemberRow(db, *group_id, to_user_id)) {
            return std::nullopt;
        }
    }

    constexpr const char* sql =
        "INSERT INTO transfers (group_id, from_user_id, to_user_id, amount_cents, note) "
        "VALUES (?, ?, ?, ?, ?);";
    Stmt stmt(db, sql);
    if (!stmt ||
        !bindOptionalId(stmt.get(), 1, group_id) ||
        sqlite3_bind_int64(stmt.get(), 2, from_user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 3, to_user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 4, amount_cents) != SQLITE_OK ||
        !bindText(stmt.get(), 5, note)) {
        return std::nullopt;
    }

    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return std::nullopt;
    }
    return sqlite3_last_insert_rowid(db);
}

bool updateTransferNote(sqlite3* db, int64_t transfer_id, const std::string& new_note) {
    constexpr const char* sql = "UPDATE transfers SET note = ? WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, new_note) ||
        sqlite3_bind_int64(stmt.get(), 2, transfer_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool deleteTransfer(sqlite3* db, int64_t transfer_id) {
    constexpr const char* sql = "DELETE FROM transfers WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, transfer_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool transferExists(sqlite3* db, int64_t transfer_id) {
    constexpr const char* sql = "SELECT 1 FROM transfers WHERE id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, transfer_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

std::optional<Transfer> getTransferById(sqlite3* db, int64_t transfer_id) {
    constexpr const char* sql =
        "SELECT id, group_id, from_user_id, to_user_id, amount_cents, note, created_at "
        "FROM transfers WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, transfer_id) != SQLITE_OK) {
        return std::nullopt;
    }
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        return mapTransferRow(stmt.get());
    }
    return std::nullopt;
}

std::vector<Transfer> listGroupTransfers(sqlite3* db, int64_t group_id) {
    std::vector<Transfer> out;
    constexpr const char* sql =
        "SELECT id, group_id, from_user_id, to_user_id, amount_cents, note, created_at "
        "FROM transfers WHERE group_id = ? ORDER BY created_at DESC, id DESC;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        out.push_back(mapTransferRow(stmt.get()));
    }
    return out;
}

std::vector<Transfer> listDirectTransfersForUser(sqlite3* db, int64_t user_id) {
    std::vector<Transfer> out;
    constexpr const char* sql =
        "SELECT id, group_id, from_user_id, to_user_id, amount_cents, note, created_at "
        "FROM transfers WHERE group_id IS NULL AND (from_user_id = ? OR to_user_id = ?) "
        "ORDER BY created_at DESC, id DESC;";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        out.push_back(mapTransferRow(stmt.get()));
    }
    return out;
}

std::vector<PaymentRecord> listPaymentsForUser(sqlite3* db, int64_t user_id, int64_t limit) {
    std::vector<PaymentRecord> out;
    constexpr const char* sql =
        "SELECT t.id, t.group_id, t.from_user_id, t.to_user_id, t.amount_cents, t.note, t.created_at, "
        "       uf.username, ut.username, COALESCE(g.name, '') "
        "FROM transfers t "
        "JOIN users uf ON uf.id = t.from_user_id "
        "JOIN users ut ON ut.id = t.to_user_id "
        "LEFT JOIN groups g ON g.id = t.group_id "
        "WHERE t.from_user_id = ? OR t.to_user_id = ? "
        "ORDER BY t.created_at DESC, t.id DESC LIMIT ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 3, limit) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        PaymentRecord p;
        p.transfer = mapTransferRow(stmt.get());
        p.from_username = colText(stmt.get(), 7);
        p.to_username = colText(stmt.get(), 8);
        p.group_name = colText(stmt.get(), 9);
        out.push_back(std::move(p));
    }
    return out;
}

std::vector<Transfer> listPairTransfers(sqlite3* db,
                                        std::optional<int64_t> group_id,
                                        int64_t user_a_id,
                                        int64_t user_b_id) {
    std::vector<Transfer> out;
    const char* sql = group_id.has_value()
        ? "SELECT id, group_id, from_user_id, to_user_id, amount_cents, note, created_at "
          "FROM transfers "
          "WHERE group_id = ? AND ((from_user_id = ? AND to_user_id = ?) OR (from_user_id = ? AND to_user_id = ?)) "
          "ORDER BY created_at DESC, id DESC;"
        : "SELECT id, group_id, from_user_id, to_user_id, amount_cents, note, created_at "
          "FROM transfers "
          "WHERE group_id IS NULL AND ((from_user_id = ? AND to_user_id = ?) OR (from_user_id = ? AND to_user_id = ?)) "
          "ORDER BY created_at DESC, id DESC;";

    Stmt stmt(db, sql);
    if (!stmt) {
        return out;
    }

    int idx = 1;
    if (group_id.has_value()) {
        if (sqlite3_bind_int64(stmt.get(), idx++, *group_id) != SQLITE_OK) {
            return out;
        }
    }
    if (sqlite3_bind_int64(stmt.get(), idx++, user_a_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), idx++, user_b_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), idx++, user_b_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), idx++, user_a_id) != SQLITE_OK) {
        return out;
    }

    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        out.push_back(mapTransferRow(stmt.get()));
    }
    return out;
}

int64_t getPairwiseNetCents(sqlite3* db,
                            std::optional<int64_t> group_id,
                            int64_t user_id,
                            int64_t other_user_id) {
    if (user_id == other_user_id) {
        return 0;
    }

    int64_t net = 0;

    const char* charge_sql = group_id.has_value()
        ? "SELECT COALESCE(SUM(CASE WHEN lender_id = ? AND borrower_id = ? THEN amount_cents "
          "WHEN lender_id = ? AND borrower_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM charges WHERE group_id = ?;"
        : "SELECT COALESCE(SUM(CASE WHEN lender_id = ? AND borrower_id = ? THEN amount_cents "
          "WHEN lender_id = ? AND borrower_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM charges WHERE group_id IS NULL;";

    {
        Stmt stmt(db, charge_sql);
        if (!stmt) {
            return 0;
        }
        int idx = 1;
        if (sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, other_user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, other_user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK) {
            return 0;
        }
        if (group_id.has_value()) {
            if (sqlite3_bind_int64(stmt.get(), idx++, *group_id) != SQLITE_OK) {
                return 0;
            }
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
            net += sqlite3_column_int64(stmt.get(), 0);
        }
    }

    const char* transfer_sql = group_id.has_value()
        ? "SELECT COALESCE(SUM(CASE WHEN from_user_id = ? AND to_user_id = ? THEN amount_cents "
          "WHEN from_user_id = ? AND to_user_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM transfers WHERE group_id = ?;"
        : "SELECT COALESCE(SUM(CASE WHEN from_user_id = ? AND to_user_id = ? THEN amount_cents "
          "WHEN from_user_id = ? AND to_user_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM transfers WHERE group_id IS NULL;";

    {
        Stmt stmt(db, transfer_sql);
        if (!stmt) {
            return 0;
        }
        int idx = 1;
        if (sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, other_user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, other_user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK) {
            return 0;
        }
        if (group_id.has_value()) {
            if (sqlite3_bind_int64(stmt.get(), idx++, *group_id) != SQLITE_OK) {
                return 0;
            }
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
            net += sqlite3_column_int64(stmt.get(), 0);
        }
    }

    return net;
}

PairBalance getPairBalance(sqlite3* db,
                           std::optional<int64_t> group_id,
                           int64_t user_id,
                           int64_t other_user_id) {
    PairBalance pb;
    pb.user_id = user_id;
    pb.other_user_id = other_user_id;
    pb.group_id = group_id;
    pb.net_cents = getPairwiseNetCents(db, group_id, user_id, other_user_id);
    return pb;
}

int64_t getUserNetCentsInScope(sqlite3* db,
                               std::optional<int64_t> group_id,
                               int64_t user_id) {
    int64_t net = 0;

    const char* charge_sql = group_id.has_value()
        ? "SELECT COALESCE(SUM(CASE WHEN lender_id = ? THEN amount_cents "
          "WHEN borrower_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM charges WHERE group_id = ?;"
        : "SELECT COALESCE(SUM(CASE WHEN lender_id = ? THEN amount_cents "
          "WHEN borrower_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM charges WHERE group_id IS NULL;";

    {
        Stmt stmt(db, charge_sql);
        if (!stmt) {
            return 0;
        }
        int idx = 1;
        if (sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK) {
            return 0;
        }
        if (group_id.has_value()) {
            if (sqlite3_bind_int64(stmt.get(), idx++, *group_id) != SQLITE_OK) {
                return 0;
            }
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
            net += sqlite3_column_int64(stmt.get(), 0);
        }
    }

    const char* transfer_sql = group_id.has_value()
        ? "SELECT COALESCE(SUM(CASE WHEN from_user_id = ? THEN amount_cents "
          "WHEN to_user_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM transfers WHERE group_id = ?;"
        : "SELECT COALESCE(SUM(CASE WHEN from_user_id = ? THEN amount_cents "
          "WHEN to_user_id = ? THEN -amount_cents ELSE 0 END), 0) "
          "FROM transfers WHERE group_id IS NULL;";

    {
        Stmt stmt(db, transfer_sql);
        if (!stmt) {
            return 0;
        }
        int idx = 1;
        if (sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), idx++, user_id) != SQLITE_OK) {
            return 0;
        }
        if (group_id.has_value()) {
            if (sqlite3_bind_int64(stmt.get(), idx++, *group_id) != SQLITE_OK) {
                return 0;
            }
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
            net += sqlite3_column_int64(stmt.get(), 0);
        }
    }

    return net;
}

std::vector<MemberBalance> getGroupBalances(sqlite3* db, int64_t group_id) {
    std::map<int64_t, int64_t> totals;

    // Seed all current group members with 0
    {
        constexpr const char* mem_sql = "SELECT user_id FROM group_members WHERE group_id = ?;";
        Stmt stmt(db, mem_sql);
        if (stmt && sqlite3_bind_int64(stmt.get(), 1, group_id) == SQLITE_OK) {
            while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
                totals[sqlite3_column_int64(stmt.get(), 0)] = 0;
            }
        }
    }

    // Apply charges in group
    {
        constexpr const char* chg_sql =
            "SELECT lender_id, borrower_id, amount_cents FROM charges WHERE group_id = ?;";
        Stmt stmt(db, chg_sql);
        if (stmt && sqlite3_bind_int64(stmt.get(), 1, group_id) == SQLITE_OK) {
            while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
                const int64_t lender = sqlite3_column_int64(stmt.get(), 0);
                const int64_t borrower = sqlite3_column_int64(stmt.get(), 1);
                const int64_t amt = sqlite3_column_int64(stmt.get(), 2);
                totals[lender] += amt;
                totals[borrower] -= amt;
            }
        }
    }

    // Apply transfers in group
    {
        constexpr const char* tr_sql =
            "SELECT from_user_id, to_user_id, amount_cents FROM transfers WHERE group_id = ?;";
        Stmt stmt(db, tr_sql);
        if (stmt && sqlite3_bind_int64(stmt.get(), 1, group_id) == SQLITE_OK) {
            while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
                const int64_t from_u = sqlite3_column_int64(stmt.get(), 0);
                const int64_t to_u = sqlite3_column_int64(stmt.get(), 1);
                const int64_t amt = sqlite3_column_int64(stmt.get(), 2);
                totals[from_u] += amt;
                totals[to_u] -= amt;
            }
        }
    }

    std::vector<MemberBalance> result;
    result.reserve(totals.size());
    for (const auto& [uid, net] : totals) {
        result.push_back({uid, net});
    }
    return result;
}

}  // namespace split::data