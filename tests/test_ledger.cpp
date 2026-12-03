#include "data/methods/bill/bill_methods.hpp"
#include "data/methods/group/group_methods.hpp"
#include "data/methods/ledger/ledger_methods.hpp"
#include "data/methods/user/user_methods.hpp"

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

int64_t findMemberNet(const std::vector<split::data::MemberBalance>& list, int64_t user_id) {
    for (const auto& m : list) {
        if (m.user_id == user_id) {
            return m.net_cents;
        }
    }
    return 0;
}

}  // namespace

int main() {
    using namespace split::data;

    const std::filesystem::path db_path = "data/test_base.db";
    resetDatabase(db_path);

    sqlite3* db = nullptr;
    assert(sqlite3_open(db_path.c_str(), &db) == SQLITE_OK);
    execSql(db, readFile("data/schema.sql"));

    // Seed users and group
    auto olek_id = createUser(db, "olek", "olek@example.com");
    auto anna_id = createUser(db, "anna", "anna@example.com");
    auto alex_id = createUser(db, "alex", "alex@example.com");
    auto outsider_id = createUser(db, "outsider", "outsider@example.com");
    assert(olek_id && anna_id && alex_id && outsider_id);

    auto group_id = createGroup(db, "Daegu Trip", *olek_id);
    assert(group_id.has_value());
    assert(addGroupMember(db, *group_id, *anna_id));
    assert(addGroupMember(db, *group_id, *alex_id));

    // 1. Create a group bill: Olek pays 1200 equally across Olek, Anna, Alex -> Anna owes 400, Alex owes 400
    auto bill1 = createEqualBill(db, *group_id, *olek_id, 1200, {*olek_id, *anna_id, *alex_id}, "Lunch");
    assert(bill1.has_value());

    // Before transfers: Olek net +800, Anna net -400, Alex net -400
    assert(getPairwiseNetCents(db, *group_id, *olek_id, *anna_id) == 400);
    assert(getPairwiseNetCents(db, *group_id, *anna_id, *olek_id) == -400);
    assert(getUserNetCentsInScope(db, *group_id, *olek_id) == 800);
    assert(getUserNetCentsInScope(db, *group_id, *anna_id) == -400);

    // 2. Record transfers inside group
    // Anna transfers 250 to Olek -> Anna still owes Olek 150
    auto t1 = recordTransfer(db, *group_id, *anna_id, *olek_id, 250, "Partial lunch");
    assert(t1.has_value() && *t1 == 1);
    assert(transferExists(db, *t1));

    // Alex transfers 400 to Olek -> Alex is settled (0)
    auto t2 = recordTransfer(db, *group_id, *alex_id, *olek_id, 400, "Settled share");
    assert(t2.has_value() && *t2 == 2);

    // Validation failures: self-transfer, non-positive amount, non-member
    assert(!recordTransfer(db, *group_id, *olek_id, *olek_id, 100).has_value());
    assert(!recordTransfer(db, *group_id, *anna_id, *olek_id, 0).has_value());
    assert(!recordTransfer(db, *group_id, *outsider_id, *olek_id, 100).has_value());

    // Check pair & group balances after transfers
    PairBalance pb = getPairBalance(db, *group_id, *olek_id, *anna_id);
    assert(pb.net_cents == 150);  // Anna still owes Olek 150

    assert(getPairwiseNetCents(db, *group_id, *olek_id, *alex_id) == 0);

    auto group_bals = getGroupBalances(db, *group_id);
    assert(group_bals.size() == 3);
    assert(findMemberNet(group_bals, *olek_id) == 150);
    assert(findMemberNet(group_bals, *anna_id) == -150);
    assert(findMemberNet(group_bals, *alex_id) == 0);

    // 3. Direct (non-group) bill & transfer isolation
    auto direct_bill = createEqualBill(db, std::nullopt, *anna_id, 600, {*anna_id, *olek_id}, "Coffee");
    assert(direct_bill.has_value());
    auto direct_t = recordTransfer(db, std::nullopt, *olek_id, *anna_id, 300, "Direct payback");
    assert(direct_t.has_value());
    assert(getPairwiseNetCents(db, std::nullopt, *anna_id, *olek_id) == 0);
    // Direct pair balance is 0, while group pair balance remains 150
    
    assert(getPairwiseNetCents(db, std::nullopt, *anna_id, *olek_id) == 0);
    assert(getPairwiseNetCents(db, *group_id, *olek_id, *anna_id) == 150);

    assert(listGroupTransfers(db, *group_id).size() == 2);
    assert(listDirectTransfersForUser(db, *olek_id).size() == 1);
    assert(listPairTransfers(db, *group_id, *olek_id, *anna_id).size() == 1);

    // 4. Update & delete transfer
    assert(updateTransferNote(db, *t1, "Updated lunch transfer"));
    auto fetched_t1 = getTransferById(db, *t1);
    assert(fetched_t1.has_value() && fetched_t1->note == "Updated lunch transfer");

    assert(deleteTransfer(db, *t2));
    assert(!transferExists(db, *t2));
    assert(getPairwiseNetCents(db, *group_id, *olek_id, *alex_id) == 400);  // reverted after deleting transfer

    sqlite3_close(db);
    std::cout << "All ledger_methods tests passed! Remaining rows saved in data/test_base.db.\n";
    return 0;
}