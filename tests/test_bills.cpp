#include "data/methods/bill/bill_methods.hpp"
#include "data/methods/group/group_methods.hpp"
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

int64_t sumCharges(const std::vector<split::data::BillCharge>& charges) {
    int64_t sum = 0;
    for (const auto& c : charges) {
        sum += c.amount_cents;
    }
    return sum;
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

    // 1. Equal split in group with remainder cents (1000 cents / 3 -> 334, 333, 333)
    // Olek pays 1000; Anna gets 333 charge, Alex gets 333 charge, Olek's own 334 has no charge row
    auto eq_bill_id = createEqualBill(
        db, *group_id, *olek_id, 1000, {*olek_id, *anna_id, *alex_id}, "Train tickets");
    assert(eq_bill_id.has_value() && *eq_bill_id == 1);
    assert(billExists(db, *eq_bill_id));

    auto eq_bill = getBillById(db, *eq_bill_id);
    assert(eq_bill.has_value());
    assert(eq_bill->group_id.has_value() && *eq_bill->group_id == *group_id);
    assert(eq_bill->payer_id == *olek_id);
    assert(eq_bill->total_cents == 1000);
    assert(eq_bill->split_mode == SplitMode::Equal);
    assert(eq_bill->note == "Train tickets");

    auto eq_charges = getBillCharges(db, *eq_bill_id);
    assert(eq_charges.size() == 2);
    assert(eq_charges[0].lender_id == *olek_id && eq_charges[0].borrower_id == *anna_id && eq_charges[0].amount_cents == 333);
    assert(eq_charges[1].lender_id == *olek_id && eq_charges[1].borrower_id == *alex_id && eq_charges[1].amount_cents == 333);
    assert(sumCharges(eq_charges) == 666);

    // Equal split validation failures: outsider not in group, total < N, empty participants
    assert(!createEqualBill(db, *group_id, *olek_id, 900, {*olek_id, *outsider_id}).has_value());
    assert(!createEqualBill(db, *group_id, *olek_id, 2, {*olek_id, *anna_id, *alex_id}).has_value());
    assert(!createEqualBill(db, *group_id, *olek_id, 500, {}).has_value());

    // 2. Percent (bps) split: 5000 bps (50%), 3333 bps (33.33%), 1667 bps (16.67%) = 10000 bps
    // On 1000 cents: Anna 500, Alex 333, Olek 167 -> charges for Anna (500) and Alex (333)
    auto pct_bill_id = createPercentBill(
        db,
        *group_id,
        *olek_id,
        1000,
        {
            {*anna_id, 5000},
            {*alex_id, 3333},
            {*olek_id, 1667},
        },
        "Hotel split");
    assert(pct_bill_id.has_value() && *pct_bill_id == 2);

    auto saved_shares = getBillShares(db, *pct_bill_id);
    assert(saved_shares.size() == 3);

    auto pct_charges = getBillCharges(db, *pct_bill_id);
    assert(pct_charges.size() == 2);
    assert(sumCharges(pct_charges) == 833);  // 1000 - 167 payer share

    // Percent split validation failure: bps sum != 10000
    assert(!createPercentBill(
                db, *group_id, *olek_id, 1000, {{*anna_id, 6000}, {*alex_id, 3000}})
                .has_value());

    // 3. Claim split with items & claimants (direct bill: group_id = std::nullopt)
    // Item 1: Pizza 1200 claimed by Anna & Alex (600 each)
    // Item 2: Coffee 300 claimed by Olek & Anna (150 each -> Anna owes 150)
    // Total = 1500, paid by Olek -> Anna owes 600 + 150 = 750, Alex owes 600
    auto claim_bill_id = createClaimBill(
        db,
        std::nullopt,
        *olek_id,
        1500,
        {
            {"Pizza", 1200, {*anna_id, *alex_id}},
            {"Coffee", 300, {*olek_id, *anna_id}},
        },
        "Cafe & dinner");
    assert(claim_bill_id.has_value() && *claim_bill_id == 3);

    auto claim_bill = getBillById(db, *claim_bill_id);
    assert(claim_bill.has_value() && !claim_bill->group_id.has_value());
    assert(claim_bill->split_mode == SplitMode::Claim);

    auto items = getBillItemsWithClaims(db, *claim_bill_id);
    assert(items.size() == 2);
    assert(items[0].name == "Pizza" && items[0].price_cents == 1200 && items[0].claimant_user_ids.size() == 2);
    assert(items[1].name == "Coffee" && items[1].price_cents == 300 && items[1].claimant_user_ids.size() == 2);

    auto claim_charges = getBillCharges(db, *claim_bill_id);
    assert(claim_charges.size() == 2);
    assert(claim_charges[0].borrower_id == *anna_id && claim_charges[0].amount_cents == 750);
    assert(claim_charges[1].borrower_id == *alex_id && claim_charges[1].amount_cents == 600);

    // Claim split validation failure: item sum (500) != total_cents (1000)
    assert(!createClaimBill(
                db, std::nullopt, *olek_id, 1000, {{"Snack", 500, {*anna_id}}})
                .has_value());

    // 4. Listing & updating notes
    assert(listGroupBills(db, *group_id).size() == 2);
    assert(listDirectBillsForUser(db, *olek_id).size() == 1);
    assert(listDirectBillsForUser(db, *anna_id).size() == 1);
    assert(listDirectBillsForUser(db, *outsider_id).empty());

    assert(updateBillNote(db, *eq_bill_id, "Updated train tickets"));
    assert(getBillById(db, *eq_bill_id)->note == "Updated train tickets");
    assert(!updateBillNote(db, 9999, "Missing"));

    // 5. deleteBill cascades to charges, shares, items, and claims
    assert(deleteBill(db, *pct_bill_id));
    assert(!billExists(db, *pct_bill_id));
    assert(getBillShares(db, *pct_bill_id).empty());
    assert(getBillCharges(db, *pct_bill_id).empty());

    assert(deleteBill(db, *claim_bill_id));
    assert(getBillItemsWithClaims(db, *claim_bill_id).empty());
    assert(getBillCharges(db, *claim_bill_id).empty());

    sqlite3_close(db);
    std::cout << "All bill_methods tests passed! Remaining rows saved in data/test_base.db.\n";
    return 0;
}