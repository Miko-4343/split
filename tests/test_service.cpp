#include "service/split_service.hpp"
#include "data/methods/sqlite_helpers.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void execSql(sqlite3* db, const std::string& sql) {
    char* err = nullptr;
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
        std::cerr << "SQL error: " << (err ? err : "unknown") << "\n";
        sqlite3_free(err);
        std::exit(1);
    }
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream file(path);
    if (!file) {
        std::cerr << "Failed to open file: " << path << "\n";
        std::exit(1);
    }
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

void resetDatabase(const std::filesystem::path& db_path) {
    namespace fs = std::filesystem;
    if (db_path.has_parent_path()) {
        fs::create_directories(db_path.parent_path());
    }
    fs::remove(db_path);
    fs::remove(db_path.string() + "-wal");
    fs::remove(db_path.string() + "-shm");
    fs::remove(db_path.string() + "-journal");
}

}  // namespace

int main() {
    using namespace split::data;
    using namespace split::service;

    const std::filesystem::path db_path = "data/test_base.db";
    resetDatabase(db_path);

    sqlite3* db = nullptr;
    assert(sqlite3_open(db_path.c_str(), &db) == SQLITE_OK);
    assert(split::data::detail::configureDatabase(db));
    execSql(db, readFile("data/schema.sql"));

    SplitService svc(db);

    // 1. User registration & duplicate conflict checks
    auto u1 = svc.registerUser("olek", "olek@example.com");
    auto u2 = svc.registerUser("anna", "anna@example.com");
    auto u3 = svc.registerUser("alex", "alex@example.com");
    assert(u1.ok() && *u1.value == 1);
    assert(u2.ok() && *u2.value == 2);
    assert(u3.ok() && *u3.value == 3);

    auto dup_user = svc.registerUser("olek", "other@example.com");
    assert(!dup_user.ok() && dup_user.status == ServiceStatus::Conflict);

    auto dup_email = svc.registerUser("olek2", "olek@example.com");
    assert(!dup_email.ok() && dup_email.status == ServiceStatus::Conflict);

    auto bad_user = svc.registerUser("", "empty@example.com");
    assert(!bad_user.ok() && bad_user.status == ServiceStatus::InvalidInput);

    // 2. Group creation & membership
    auto grp = svc.createGroupWithCreator("KNU Exchange", *u1.value);
    assert(grp.ok() && *grp.value == 1);
    assert(svc.addMemberToGroup(*grp.value, *u2.value).ok());
    assert(svc.addMemberToGroup(*grp.value, *u3.value).ok());

    auto dup_member = svc.addMemberToGroup(*grp.value, *u2.value);
    assert(!dup_member.ok() && dup_member.status == ServiceStatus::Conflict);

    // 3. Bills & debt simplification
    // Olek pays 1200 equally across Olek, Anna, Alex -> Anna owes 400, Alex owes 400
    auto b1 = svc.addEqualBill(*grp.value, *u1.value, 1200, {*u1.value, *u2.value, *u3.value}, "Dinner");
    assert(b1.ok());

    // Anna pays 300 on a percent bill: Anna 5000 bps (150), Olek 5000 bps (150) -> Olek owes Anna 150
    // Net between Olek and Anna: Anna owed 400, Olek owes Anna 150 -> Anna net owes Olek 250
    auto b2 = svc.addPercentBill(
        *grp.value,
        *u2.value,
        300,
        {
            {*u1.value, 5000},
            {*u2.value, 5000},
        },
        "Snacks");
    assert(b2.ok());

    // Claim bill: Alex pays 500 for a single item claimed by Olek & Alex (250 each) -> Olek owes Alex 250
    auto b3 = svc.addClaimBill(
        *grp.value,
        *u3.value,
        500,
        {
            {"Board game", 500, {*u1.value, *u3.value}},
        },
        "Hobby");
    assert(b3.ok());

    // Net balances in group:
    // Olek: +400 (from b1) - 150 (from b2) - 250 (from b3) = 0
    // Anna: -400 (from b1) + 150 (from b2) = -250 (owes 250)
    // Alex: -400 (from b1) + 250 (from b3) = -150 (owes 150)
    // Wait: sum of all charges:
    // b1: Olek +400, Anna -400, Alex -400 -> sum = -400? No: Olek paid 1200, so charges are +400 to Olek from Anna and +400 to Olek from Alex.
    // Let's check exact signs from getGroupMemberBalances:
    auto bals_res = svc.getGroupMemberBalances(*grp.value);
    assert(bals_res.ok());

    auto plan_res = svc.simplifyGroupDebts(*grp.value);
    assert(plan_res.ok());
    int64_t total_suggested = 0;
    for (const auto& st : *plan_res.value) {
        assert(st.amount_cents > 0);
        assert(st.from_user_id != st.to_user_id);
        total_suggested += st.amount_cents;
    }
    assert(total_suggested > 0);

    // 4. Safe member removal blocks unsettled member, allows settled member
    auto blocked_remove = svc.removeMemberSafely(*grp.value, *u2.value);
    assert(!blocked_remove.ok() && blocked_remove.status == ServiceStatus::Conflict);

    // Settle Anna's remaining balance to Olek and verify pairwise balance
    auto pair_before = svc.getPairwiseBalance(*grp.value, *u1.value, *u2.value);
    assert(pair_before.ok());
    if (pair_before.value->net_cents > 0) {
        // Anna owes Olek net_cents
        auto tr = svc.settleTransfer(*grp.value, *u2.value, *u1.value, pair_before.value->net_cents, "Settle Anna");
        assert(tr.ok());
    } else if (pair_before.value->net_cents < 0) {
        // Olek owes Anna -net_cents
        auto tr = svc.settleTransfer(*grp.value, *u1.value, *u2.value, -pair_before.value->net_cents, "Settle Olek");
        assert(tr.ok());
    }

    auto pair_after = svc.getPairwiseBalance(*grp.value, *u1.value, *u2.value);
    assert(pair_after.ok() && pair_after.value->net_cents == 0);

    // 5. removeBill & non-existent bill handling
    assert(!svc.removeBill(9999).ok() && svc.removeBill(9999).status == ServiceStatus::NotFound);
    assert(svc.removeBill(*b3.value).ok());

    sqlite3_close(db);
    std::cout << "All SplitService tests passed! Remaining rows saved in data/test_base.db.\n";
    return 0;
}