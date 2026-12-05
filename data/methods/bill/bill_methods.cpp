#include "bill_methods.hpp"
#include "../sqlite_helpers.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace split::data {
namespace {

using detail::Stmt;
using detail::Transaction;
using detail::bindOptionalId;
using detail::bindText;
using detail::colOptionalId;
using detail::colText;

const char* splitModeToStr(SplitMode mode) {
    switch (mode) {
        case SplitMode::Equal:
            return "equal";
        case SplitMode::Percent:
            return "percent";
        case SplitMode::Claim:
            return "claim";
    }
    return "equal";
}

SplitMode splitModeFromStr(const std::string& s) {
    if (s == "percent") {
        return SplitMode::Percent;
    }
    if (s == "claim") {
        return SplitMode::Claim;
    }
    return SplitMode::Equal;
}

bool validateBillContext(sqlite3* db,
                         std::optional<int64_t> group_id,
                         int64_t payer_id,
                         int64_t total_cents) {
    if (total_cents <= 0 || !detail::userExistsRow(db, payer_id)) {
        return false;
    }
    if (group_id.has_value()) {
        if (!detail::groupExistsRow(db, *group_id) ||
            !detail::isGroupMemberRow(db, *group_id, payer_id)) {
            return false;
        }
    }
    return true;
}

bool validateParticipant(sqlite3* db, std::optional<int64_t> group_id, int64_t user_id) {
    if (!detail::userExistsRow(db, user_id)) {
        return false;
    }
    if (group_id.has_value() && !detail::isGroupMemberRow(db, *group_id, user_id)) {
        return false;
    }
    return true;
}

std::optional<int64_t> insertBillHeader(sqlite3* db,
                                      std::optional<int64_t> group_id,
                                      int64_t payer_id,
                                      int64_t total_cents,
                                      SplitMode mode,
                                      const std::string& note) {
    constexpr const char* sql =
        "INSERT INTO bills (group_id, payer_id, total_cents, split_mode, note) "
        "VALUES (?, ?, ?, ?, ?);";
    Stmt stmt(db, sql);
    const char* mode_str = splitModeToStr(mode);
    if (!stmt ||
        !bindOptionalId(stmt.get(), 1, group_id) ||
        sqlite3_bind_int64(stmt.get(), 2, payer_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 3, total_cents) != SQLITE_OK ||
        sqlite3_bind_text(stmt.get(), 4, mode_str, -1, SQLITE_STATIC) != SQLITE_OK ||
        !bindText(stmt.get(), 5, note)) {
        return std::nullopt;
    }

    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return std::nullopt;
    }
    return sqlite3_last_insert_rowid(db);
}

bool insertCharges(sqlite3* db,
                   int64_t bill_id,
                   std::optional<int64_t> group_id,
                   int64_t lender_id,
                   const std::map<int64_t, int64_t>& borrower_amounts,
                   const std::string& note) {
    constexpr const char* sql =
        "INSERT INTO charges (bill_id, group_id, lender_id, borrower_id, amount_cents, note) "
        "VALUES (?, ?, ?, ?, ?, ?);";

    for (const auto& [borrower_id, amount_cents] : borrower_amounts) {
        if (borrower_id == lender_id || amount_cents <= 0) {
            continue;
        }
        Stmt stmt(db, sql);
        if (!stmt ||
            sqlite3_bind_int64(stmt.get(), 1, bill_id) != SQLITE_OK ||
            !bindOptionalId(stmt.get(), 2, group_id) ||
            sqlite3_bind_int64(stmt.get(), 3, lender_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), 4, borrower_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), 5, amount_cents) != SQLITE_OK ||
            !bindText(stmt.get(), 6, note)) {
            return false;
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            return false;
        }
    }
    return true;
}

Bill mapBillRow(sqlite3_stmt* stmt) {
    Bill b;
    b.id = sqlite3_column_int64(stmt, 0);
    b.group_id = colOptionalId(stmt, 1);
    b.payer_id = sqlite3_column_int64(stmt, 2);
    b.total_cents = sqlite3_column_int64(stmt, 3);
    b.split_mode = splitModeFromStr(colText(stmt, 4));
    b.note = colText(stmt, 5);
    b.created_at = sqlite3_column_int64(stmt, 6);
    return b;
}

}  // namespace

std::optional<int64_t> createEqualBill(sqlite3* db,
                                       std::optional<int64_t> group_id,
                                       int64_t payer_id,
                                       int64_t total_cents,
                                       const std::vector<int64_t>& participant_user_ids,
                                       const std::string& note) {
    if (participant_user_ids.empty()) {
        return std::nullopt;
    }

    // Deduplicate while preserving order
    std::vector<int64_t> unique_users;
    std::set<int64_t> seen;
    for (int64_t uid : participant_user_ids) {
        if (seen.insert(uid).second) {
            unique_users.push_back(uid);
        }
    }

    const int64_t n = static_cast<int64_t>(unique_users.size());
    if (total_cents < n) {
        // Every distinct participant gets at least 1 cent if split equally among N people
        return std::nullopt;
    }

    Transaction tx(db);
    if (!tx.active() || !validateBillContext(db, group_id, payer_id, total_cents)) {
        return std::nullopt;
    }

    for (int64_t uid : unique_users) {
        if (!validateParticipant(db, group_id, uid)) {
            return std::nullopt;
        }
    }

    auto bill_id = insertBillHeader(db, group_id, payer_id, total_cents, SplitMode::Equal, note);
    if (!bill_id.has_value()) {
        return std::nullopt;
    }

    const int64_t base_share = total_cents / n;
    const int64_t remainder = total_cents % n;

    std::map<int64_t, int64_t> borrower_amounts;
    for (int64_t i = 0; i < n; ++i) {
        const int64_t share = base_share + (i < remainder ? 1 : 0);
        if (unique_users[static_cast<size_t>(i)] != payer_id) {
            borrower_amounts[unique_users[static_cast<size_t>(i)]] = share;
        }
    }

    if (!insertCharges(db, *bill_id, group_id, payer_id, borrower_amounts, note)) {
        return std::nullopt;
    }

    if (!tx.commit()) {
        return std::nullopt;
    }

    return bill_id;
}

std::optional<int64_t> createPercentBill(sqlite3* db,
                                         std::optional<int64_t> group_id,
                                         int64_t payer_id,
                                         int64_t total_cents,
                                         const std::vector<BillShareInput>& shares,
                                         const std::string& note) {
    if (shares.empty()) {
        return std::nullopt;
    }

    int64_t total_bps = 0;
    std::set<int64_t> seen_users;
    for (const auto& s : shares) {
        if (s.bps < 0 || s.bps > 10000 || !seen_users.insert(s.user_id).second) {
            return std::nullopt;
        }
        total_bps += s.bps;
    }
    if (total_bps != 10000) {
        return std::nullopt;
    }

    Transaction tx(db);
    if (!tx.active() || !validateBillContext(db, group_id, payer_id, total_cents)) {
        return std::nullopt;
    }

    for (const auto& s : shares) {
        if (!validateParticipant(db, group_id, s.user_id)) {
            return std::nullopt;
        }
    }

    auto bill_id = insertBillHeader(db, group_id, payer_id, total_cents, SplitMode::Percent, note);
    if (!bill_id.has_value()) {
        return std::nullopt;
    }

    constexpr const char* insert_share_sql =
        "INSERT INTO bill_shares (bill_id, user_id, bps) VALUES (?, ?, ?);";

    struct ShareCalc {
        int64_t user_id;
        int64_t exact_floor;
        int64_t rem_num;
    };
    std::vector<ShareCalc> calcs;
    calcs.reserve(shares.size());

    int64_t allocated_floor = 0;
    for (const auto& s : shares) {
        Stmt stmt(db, insert_share_sql);
        if (!stmt ||
            sqlite3_bind_int64(stmt.get(), 1, *bill_id) != SQLITE_OK ||
            sqlite3_bind_int64(stmt.get(), 2, s.user_id) != SQLITE_OK ||
            sqlite3_bind_int(stmt.get(), 3, s.bps) != SQLITE_OK ||
            sqlite3_step(stmt.get()) != SQLITE_DONE) {
            return std::nullopt;
        }

        const __int128 prod = static_cast<__int128>(total_cents) * static_cast<__int128>(s.bps);
        const int64_t fl = static_cast<int64_t>(prod / 10000);
        const int64_t rem = static_cast<int64_t>(prod % 10000);
        allocated_floor += fl;
        calcs.push_back({s.user_id, fl, rem});
    }

    int64_t leftover_cents = total_cents - allocated_floor;
    std::vector<size_t> order(calcs.size());
    for (size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return calcs[a].rem_num > calcs[b].rem_num;
    });

    std::map<int64_t, int64_t> borrower_amounts;
    for (size_t idx : order) {
        int64_t cents = calcs[idx].exact_floor;
        if (leftover_cents > 0) {
            cents += 1;
            --leftover_cents;
        }
        if (calcs[idx].user_id != payer_id) {
            borrower_amounts[calcs[idx].user_id] = cents;
        }
    }

    if (!insertCharges(db, *bill_id, group_id, payer_id, borrower_amounts, note)) {
        return std::nullopt;
    }

    if (!tx.commit()) {
        return std::nullopt;
    }
    return bill_id;
}

std::optional<int64_t> createClaimBill(sqlite3* db,
                                       std::optional<int64_t> group_id,
                                       int64_t payer_id,
                                       int64_t total_cents,
                                       const std::vector<BillItemInput>& items,
                                       const std::string& note) {
    if (items.empty()) {
        return std::nullopt;
    }

    int64_t items_sum = 0;
    for (const auto& item : items) {
        if (item.name.empty() || item.price_cents <= 0) {
            return std::nullopt;
        }
        items_sum += item.price_cents;
    }
    if (items_sum != total_cents) {
        return std::nullopt;
    }

    Transaction tx(db);
    if (!tx.active() || !validateBillContext(db, group_id, payer_id, total_cents)) {
        return std::nullopt;
    }

    for (const auto& item : items) {
        for (int64_t uid : item.claimant_user_ids) {
            if (!validateParticipant(db, group_id, uid)) {
                return std::nullopt;
            }
        }
    }

    auto bill_id = insertBillHeader(db, group_id, payer_id, total_cents, SplitMode::Claim, note);
    if (!bill_id.has_value()) {
        return std::nullopt;
    }

    constexpr const char* insert_item_sql =
        "INSERT INTO bill_items (bill_id, name, price_cents) VALUES (?, ?, ?);";
    constexpr const char* insert_claim_sql =
        "INSERT INTO item_claims (item_id, user_id) VALUES (?, ?);";

    std::map<int64_t, int64_t> borrower_amounts;

    for (const auto& item : items) {
        Stmt item_stmt(db, insert_item_sql);
        if (!item_stmt ||
            sqlite3_bind_int64(item_stmt.get(), 1, *bill_id) != SQLITE_OK ||
            !bindText(item_stmt.get(), 2, item.name) ||
            sqlite3_bind_int64(item_stmt.get(), 3, item.price_cents) != SQLITE_OK ||
            sqlite3_step(item_stmt.get()) != SQLITE_DONE) {
            return std::nullopt;
        }

        const int64_t item_id = sqlite3_last_insert_rowid(db);

        std::vector<int64_t> claimants;
        std::set<int64_t> seen;
        for (int64_t uid : item.claimant_user_ids) {
            if (seen.insert(uid).second) {
                claimants.push_back(uid);
                Stmt claim_stmt(db, insert_claim_sql);
                if (!claim_stmt ||
                    sqlite3_bind_int64(claim_stmt.get(), 1, item_id) != SQLITE_OK ||
                    sqlite3_bind_int64(claim_stmt.get(), 2, uid) != SQLITE_OK ||
                    sqlite3_step(claim_stmt.get()) != SQLITE_DONE) {
                    return std::nullopt;
                }
            }
        }

        std::sort(claimants.begin(), claimants.end());
        const int64_t k = static_cast<int64_t>(claimants.size());
        if (k > 0) {
            const int64_t base_cents = item.price_cents / k;
            const int64_t rem_cents = item.price_cents % k;

            for (int64_t i = 0; i < k; ++i) {
                const int64_t share = base_cents + (i < rem_cents ? 1 : 0);
                const int64_t uid = claimants[static_cast<size_t>(i)];
                if (uid != payer_id) {
                    borrower_amounts[uid] += share;
                }
            }
        }
    }

    if (!insertCharges(db, *bill_id, group_id, payer_id, borrower_amounts, note)) {
        return std::nullopt;
    }

    if (!tx.commit()) {
        return std::nullopt;
    }
    return bill_id;
}

bool updateBillNote(sqlite3* db, int64_t bill_id, const std::string& new_note) {
    constexpr const char* sql = "UPDATE bills SET note = ? WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt ||
        !bindText(stmt.get(), 1, new_note) ||
        sqlite3_bind_int64(stmt.get(), 2, bill_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool updateBillItemClaims(sqlite3* db,
                          int64_t bill_id,
                          int64_t user_id,
                          const std::vector<int64_t>& claimed_item_ids) {
    Transaction tx(db);
    if (!tx.active()) {
        return false;
    }

    auto bill = getBillById(db, bill_id);
    if (!bill.has_value() || bill->split_mode != SplitMode::Claim) {
        return false;
    }

    if (!validateParticipant(db, bill->group_id, user_id)) {
        return false;
    }

    auto items = getBillItemsWithClaims(db, bill_id);
    std::set<int64_t> valid_item_ids;
    for (const auto& item : items) {
        valid_item_ids.insert(item.id);
    }

    std::set<int64_t> desired_item_ids;
    for (int64_t item_id : claimed_item_ids) {
        if (valid_item_ids.find(item_id) == valid_item_ids.end()) {
            return false;
        }
        desired_item_ids.insert(item_id);
    }

    // 1. Remove this user's previous claims for all items in this bill
    constexpr const char* del_claims_sql =
        "DELETE FROM item_claims "
        "WHERE user_id = ? AND item_id IN (SELECT id FROM bill_items WHERE bill_id = ?);";
    {
        Stmt del_stmt(db, del_claims_sql);
        if (!del_stmt ||
            sqlite3_bind_int64(del_stmt.get(), 1, user_id) != SQLITE_OK ||
            sqlite3_bind_int64(del_stmt.get(), 2, bill_id) != SQLITE_OK ||
            sqlite3_step(del_stmt.get()) != SQLITE_DONE) {
            return false;
        }
    }

    // 2. Insert this user's newly selected claims
    constexpr const char* ins_claim_sql =
        "INSERT INTO item_claims (item_id, user_id) VALUES (?, ?);";
    for (int64_t item_id : desired_item_ids) {
        Stmt ins_stmt(db, ins_claim_sql);
        if (!ins_stmt ||
            sqlite3_bind_int64(ins_stmt.get(), 1, item_id) != SQLITE_OK ||
            sqlite3_bind_int64(ins_stmt.get(), 2, user_id) != SQLITE_OK ||
            sqlite3_step(ins_stmt.get()) != SQLITE_DONE) {
            return false;
        }
    }

    // 3. Recompute borrower obligations across all items in this bill
    std::map<int64_t, int64_t> borrower_amounts;
    for (const auto& item : items) {
        std::vector<int64_t> claimants;
        for (int64_t cid : item.claimant_user_ids) {
            if (cid != user_id) {
                claimants.push_back(cid);
            }
        }
        if (desired_item_ids.find(item.id) != desired_item_ids.end()) {
            claimants.push_back(user_id);
        }
        std::sort(claimants.begin(), claimants.end());
        claimants.erase(std::unique(claimants.begin(), claimants.end()), claimants.end());

        const int64_t k = static_cast<int64_t>(claimants.size());
        if (k == 0) {
            continue;
        }
        const int64_t base_cents = item.price_cents / k;
        const int64_t rem_cents = item.price_cents % k;
        for (int64_t i = 0; i < k; ++i) {
            const int64_t share = base_cents + (i < rem_cents ? 1 : 0);
            const int64_t uid = claimants[static_cast<size_t>(i)];
            if (uid != bill->payer_id) {
                borrower_amounts[uid] += share;
            }
        }
    }

    // 4. Replace rows in charges for this bill
    constexpr const char* del_charges_sql = "DELETE FROM charges WHERE bill_id = ?;";
    {
        Stmt del_charges(db, del_charges_sql);
        if (!del_charges ||
            sqlite3_bind_int64(del_charges.get(), 1, bill_id) != SQLITE_OK ||
            sqlite3_step(del_charges.get()) != SQLITE_DONE) {
            return false;
        }
    }

    if (!insertCharges(db, bill_id, bill->group_id, bill->payer_id, borrower_amounts, bill->note)) {
        return false;
    }

    return tx.commit();
}

std::optional<int64_t> addBillItem(sqlite3* db, int64_t bill_id, const std::string& name,
                                   int64_t price_cents) {
    if (!db || price_cents <= 0 || name.empty()) {
        return std::nullopt;
    }
    Transaction tx(db);
    if (!tx.active()) {
        return std::nullopt;
    }
    auto bill = getBillById(db, bill_id);
    if (!bill || bill->split_mode != SplitMode::Claim) {
        return std::nullopt;
    }
    Stmt ins(db, "INSERT INTO bill_items (bill_id, name, price_cents) VALUES (?, ?, ?);");
    if (!ins ||
        sqlite3_bind_int64(ins.get(), 1, bill_id) != SQLITE_OK ||
        !bindText(ins.get(), 2, name) ||
        sqlite3_bind_int64(ins.get(), 3, price_cents) != SQLITE_OK ||
        sqlite3_step(ins.get()) != SQLITE_DONE) {
        return std::nullopt;
    }
    const int64_t item_id = sqlite3_last_insert_rowid(db);
    Stmt upd(db, "UPDATE bills SET total_cents = total_cents + ? WHERE id = ?;");
    if (!upd ||
        sqlite3_bind_int64(upd.get(), 1, price_cents) != SQLITE_OK ||
        sqlite3_bind_int64(upd.get(), 2, bill_id) != SQLITE_OK ||
        sqlite3_step(upd.get()) != SQLITE_DONE) {
        return std::nullopt;
    }
    if (!tx.commit()) {
        return std::nullopt;
    }
    return item_id;
}

bool deleteBill(sqlite3* db, int64_t bill_id) {
    constexpr const char* sql = "DELETE FROM bills WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, bill_id) != SQLITE_OK) {
        return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return false;
    }
    return sqlite3_changes(db) == 1;
}

bool billExists(sqlite3* db, int64_t bill_id) {
    constexpr const char* sql = "SELECT 1 FROM bills WHERE id = ? LIMIT 1;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, bill_id) != SQLITE_OK) {
        return false;
    }
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

std::optional<Bill> getBillById(sqlite3* db, int64_t bill_id) {
    constexpr const char* sql =
        "SELECT id, group_id, payer_id, total_cents, split_mode, note, created_at "
        "FROM bills WHERE id = ?;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, bill_id) != SQLITE_OK) {
        return std::nullopt;
    }
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        return mapBillRow(stmt.get());
    }
    return std::nullopt;
}

std::vector<Bill> listGroupBills(sqlite3* db, int64_t group_id) {
    std::vector<Bill> bills;
    constexpr const char* sql =
        "SELECT id, group_id, payer_id, total_cents, split_mode, note, created_at "
        "FROM bills WHERE group_id = ? ORDER BY created_at DESC, id DESC;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, group_id) != SQLITE_OK) {
        return bills;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        bills.push_back(mapBillRow(stmt.get()));
    }
    return bills;
}

std::vector<Bill> listDirectBillsForUser(sqlite3* db, int64_t user_id) {
    std::vector<Bill> bills;
    constexpr const char* sql =
        "SELECT DISTINCT b.id, b.group_id, b.payer_id, b.total_cents, b.split_mode, b.note, b.created_at "
        "FROM bills b "
        "LEFT JOIN charges c ON c.bill_id = b.id "
        "WHERE b.group_id IS NULL AND (b.payer_id = ? OR c.borrower_id = ?) "
        "ORDER BY b.created_at DESC, b.id DESC;";
    Stmt stmt(db, sql);
    if (!stmt ||
        sqlite3_bind_int64(stmt.get(), 1, user_id) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, user_id) != SQLITE_OK) {
        return bills;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        bills.push_back(mapBillRow(stmt.get()));
    }
    return bills;
}

std::vector<BillShare> getBillShares(sqlite3* db, int64_t bill_id) {
    std::vector<BillShare> shares;
    constexpr const char* sql =
        "SELECT bill_id, user_id, bps FROM bill_shares WHERE bill_id = ? ORDER BY user_id ASC;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, bill_id) != SQLITE_OK) {
        return shares;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        BillShare s;
        s.bill_id = sqlite3_column_int64(stmt.get(), 0);
        s.user_id = sqlite3_column_int64(stmt.get(), 1);
        s.bps = sqlite3_column_int(stmt.get(), 2);
        shares.push_back(s);
    }
    return shares;
}

std::vector<BillItem> getBillItemsWithClaims(sqlite3* db, int64_t bill_id) {
    std::vector<BillItem> items;
    constexpr const char* item_sql =
        "SELECT id, bill_id, name, price_cents FROM bill_items WHERE bill_id = ? ORDER BY id ASC;";
    Stmt item_stmt(db, item_sql);
    if (!item_stmt || sqlite3_bind_int64(item_stmt.get(), 1, bill_id) != SQLITE_OK) {
        return items;
    }

    while (sqlite3_step(item_stmt.get()) == SQLITE_ROW) {
        BillItem item;
        item.id = sqlite3_column_int64(item_stmt.get(), 0);
        item.bill_id = sqlite3_column_int64(item_stmt.get(), 1);
        item.name = colText(item_stmt.get(), 2);
        item.price_cents = sqlite3_column_int64(item_stmt.get(), 3);

        constexpr const char* claim_sql =
            "SELECT user_id FROM item_claims WHERE item_id = ? ORDER BY user_id ASC;";
        Stmt claim_stmt(db, claim_sql);
        if (claim_stmt && sqlite3_bind_int64(claim_stmt.get(), 1, item.id) == SQLITE_OK) {
            while (sqlite3_step(claim_stmt.get()) == SQLITE_ROW) {
                item.claimant_user_ids.push_back(sqlite3_column_int64(claim_stmt.get(), 0));
            }
        }

        items.push_back(std::move(item));
    }

    return items;
}

std::vector<BillCharge> getBillCharges(sqlite3* db, int64_t bill_id) {
    std::vector<BillCharge> charges;
    constexpr const char* sql =
        "SELECT id, bill_id, group_id, lender_id, borrower_id, amount_cents, note "
        "FROM charges WHERE bill_id = ? ORDER BY id ASC;";
    Stmt stmt(db, sql);
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, bill_id) != SQLITE_OK) {
        return charges;
    }
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        BillCharge c;
        c.id = sqlite3_column_int64(stmt.get(), 0);
        c.bill_id = sqlite3_column_int64(stmt.get(), 1);
        c.group_id = colOptionalId(stmt.get(), 2);
        c.lender_id = sqlite3_column_int64(stmt.get(), 3);
        c.borrower_id = sqlite3_column_int64(stmt.get(), 4);
        c.amount_cents = sqlite3_column_int64(stmt.get(), 5);
        c.note = colText(stmt.get(), 6);
        charges.push_back(std::move(c));
    }
    return charges;
}

}  // namespace split::data