#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::data {

enum class SplitMode {
    Equal,
    Percent,
    Claim
};

struct BillShareInput {
    int64_t user_id = 0;
    int32_t bps = 0;  // 0..10000; sum across shares must equal 10000
};

struct BillItemInput {
    std::string name;
    int64_t price_cents = 0;
    std::vector<int64_t> claimant_user_ids;
};

struct Bill {
    int64_t id = 0;
    std::optional<int64_t> group_id;
    int64_t payer_id = 0;
    int64_t total_cents = 0;
    SplitMode split_mode = SplitMode::Equal;
    std::string note;
    int64_t created_at = 0;
};

struct BillShare {
    int64_t bill_id = 0;
    int64_t user_id = 0;
    int32_t bps = 0;
};

struct BillItem {
    int64_t id = 0;
    int64_t bill_id = 0;
    std::string name;
    int64_t price_cents = 0;
    std::vector<int64_t> claimant_user_ids;
};

struct BillCharge {
    int64_t id = 0;
    int64_t bill_id = 0;
    std::optional<int64_t> group_id;
    int64_t lender_id = 0;
    int64_t borrower_id = 0;
    int64_t amount_cents = 0;
    std::string note;
};

// Creation methods (atomically insert bill + split rows + charges)
std::optional<int64_t> createEqualBill(sqlite3* db,
                                       std::optional<int64_t> group_id,
                                       int64_t payer_id,
                                       int64_t total_cents,
                                       const std::vector<int64_t>& participant_user_ids,
                                       const std::string& note = "");

std::optional<int64_t> createPercentBill(sqlite3* db,
                                         std::optional<int64_t> group_id,
                                         int64_t payer_id,
                                         int64_t total_cents,
                                         const std::vector<BillShareInput>& shares,
                                         const std::string& note = "");

std::optional<int64_t> createClaimBill(sqlite3* db,
                                       std::optional<int64_t> group_id,
                                       int64_t payer_id,
                                       int64_t total_cents,
                                       const std::vector<BillItemInput>& items,
                                       const std::string& note = "");

// Mutations & lookups
bool updateBillNote(sqlite3* db, int64_t bill_id, const std::string& new_note);
bool updateBillItemClaims(sqlite3* db,
                          int64_t bill_id,
                          int64_t user_id,
                          const std::vector<int64_t>& claimed_item_ids);
bool deleteBill(sqlite3* db, int64_t bill_id);

// Adds an item to a Claim bill and raises the bill total by its price.
// Returns the new item id. Claims and charges are not changed.
std::optional<int64_t> addBillItem(sqlite3* db, int64_t bill_id, const std::string& name,
                                   int64_t price_cents);
bool billExists(sqlite3* db, int64_t bill_id);

std::optional<Bill> getBillById(sqlite3* db, int64_t bill_id);
std::vector<Bill> listGroupBills(sqlite3* db, int64_t group_id);
std::vector<Bill> listDirectBillsForUser(sqlite3* db, int64_t user_id);

std::vector<BillShare> getBillShares(sqlite3* db, int64_t bill_id);
std::vector<BillItem> getBillItemsWithClaims(sqlite3* db, int64_t bill_id);
std::vector<BillCharge> getBillCharges(sqlite3* db, int64_t bill_id);

}  // namespace split::data