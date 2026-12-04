#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::data {

struct Transfer {
    int64_t id = 0;
    std::optional<int64_t> group_id;
    int64_t from_user_id = 0;
    int64_t to_user_id = 0;
    int64_t amount_cents = 0;
    std::string note;
    int64_t created_at = 0;
};

struct PairBalance {
    int64_t user_id = 0;
    int64_t other_user_id = 0;
    std::optional<int64_t> group_id;
    int64_t net_cents = 0;  // > 0: other_user_id owes user_id; < 0: user_id owes other_user_id
};

struct MemberBalance {
    int64_t user_id = 0;
    int64_t net_cents = 0;  // Net position across the group (positive = net owed to user, negative = net owed by user)
};

// Transfer mutations & lookups
std::optional<int64_t> recordTransfer(sqlite3* db,
                                    std::optional<int64_t> group_id,
                                    int64_t from_user_id,
                                    int64_t to_user_id,
                                    int64_t amount_cents,
                                    const std::string& note = "");

bool updateTransferNote(sqlite3* db, int64_t transfer_id, const std::string& new_note);
bool deleteTransfer(sqlite3* db, int64_t transfer_id);
bool transferExists(sqlite3* db, int64_t transfer_id);

std::optional<Transfer> getTransferById(sqlite3* db, int64_t transfer_id);
std::vector<Transfer> listGroupTransfers(sqlite3* db, int64_t group_id);
std::vector<Transfer> listDirectTransfersForUser(sqlite3* db, int64_t user_id);

// Every transfer the user sent or received (all groups and direct), newest
// first, with the people's usernames and the group's name for display.
struct PaymentRecord {
    Transfer transfer;
    std::string from_username;
    std::string to_username;
    std::string group_name;  // empty for direct (non-group) payments
};
std::vector<PaymentRecord> listPaymentsForUser(sqlite3* db, int64_t user_id, int64_t limit);
std::vector<Transfer> listPairTransfers(sqlite3* db,
                                        std::optional<int64_t> group_id,
                                        int64_t user_a_id,
                                        int64_t user_b_id);

// Balance queries (group_id set = group ledger; group_id nullopt = direct / non-group ledger)
int64_t getPairwiseNetCents(sqlite3* db,
                            std::optional<int64_t> group_id,
                            int64_t user_id,
                            int64_t other_user_id);

PairBalance getPairBalance(sqlite3* db,
                           std::optional<int64_t> group_id,
                           int64_t user_id,
                           int64_t other_user_id);

int64_t getUserNetCentsInScope(sqlite3* db,
                               std::optional<int64_t> group_id,
                               int64_t user_id);

std::vector<MemberBalance> getGroupBalances(sqlite3* db, int64_t group_id);

}  // namespace split::data