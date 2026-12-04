#pragma once

#include "data/methods/bill/bill_methods.hpp"
#include "data/methods/friend/friend_methods.hpp"
#include "data/methods/group/group_methods.hpp"
#include "data/methods/ledger/ledger_methods.hpp"
#include "data/methods/user/user_methods.hpp"

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::service {

enum class ServiceStatus {
    Ok = 0,
    InvalidInput,
    NotFound,
    Conflict,
    Unauthorized,
    Forbidden,
    DatabaseError
};

struct AuthSession {
    int64_t user_id = 0;
    std::string token;
};

template <typename T>
struct ServiceResult {
    ServiceStatus status = ServiceStatus::DatabaseError;
    std::string error;
    std::optional<T> value;

    bool ok() const noexcept { return status == ServiceStatus::Ok && value.has_value(); }
};

struct SuggestedTransfer {
    int64_t from_user_id = 0;  // debtor paying
    int64_t to_user_id = 0;    // creditor receiving
    int64_t amount_cents = 0;
};

class SplitService {
public:
    explicit SplitService(sqlite3* db);

    // Auth & Authorization
    ServiceResult<AuthSession> registerWithPassword(const std::string& username,
                                                    const std::string& email,
                                                    const std::string& password,
                                                    const std::string& photo_url = "",
                                                    const std::string& bio = "");
    ServiceResult<AuthSession> loginWithPassword(const std::string& login,
                                                 const std::string& password);
    ServiceResult<int64_t> authenticateToken(const std::string& token);

    // ---- Email verification ----
    // New accounts start unverified; a 6-digit code is emailed and must be
    // entered before the account can use the app.
    static constexpr int kEmailCodeTtlSeconds = 15 * 60;
    static constexpr int kEmailCodeResendSeconds = 60;
    static constexpr int kEmailCodeMaxAttempts = 5;

    struct EmailCode {
        std::string email;     // where to send it
        std::string username;
        std::string code;      // plain code, only kept in memory to send it
    };

    // Creates a fresh code (replacing any earlier one). Refuses within
    // kEmailCodeResendSeconds of the last one with Conflict, and with
    // InvalidInput if the email is already verified.
    ServiceResult<EmailCode> createEmailVerificationCode(int64_t user_id);
    // Checks a code; on success marks the email verified.
    ServiceResult<bool> verifyEmailCode(int64_t user_id, const std::string& code);
    bool isEmailVerified(int64_t user_id);
    // Seconds until a new code may be requested (0 if allowed now).
    int64_t emailCodeResendWait(int64_t user_id);
    ServiceResult<bool> logoutToken(const std::string& token);
    bool isMemberOfGroup(int64_t group_id, int64_t user_id);

    struct BillDetails {
        data::Bill bill;
        std::vector<data::BillShare> shares;
        std::vector<data::BillItem> items;
        std::vector<data::BillCharge> charges;
    };

    // Users & Groups
    ServiceResult<int64_t> registerUser(const std::string& username,
                                        const std::string& email,
                                        const std::string& photo_url = "",
                                        const std::string& bio = "");

    ServiceResult<int64_t> createGroupWithCreator(const std::string& name,
                                                  int64_t creator_user_id);

    ServiceResult<bool> addMemberToGroup(int64_t group_id, int64_t user_id);
    ServiceResult<bool> removeMemberSafely(int64_t group_id, int64_t user_id);

    // Bills
    ServiceResult<int64_t> addEqualBill(std::optional<int64_t> group_id,
                                        int64_t payer_id,
                                        int64_t total_cents,
                                        const std::vector<int64_t>& participant_user_ids,
                                        const std::string& note = "");

    ServiceResult<int64_t> addPercentBill(std::optional<int64_t> group_id,
                                          int64_t payer_id,
                                          int64_t total_cents,
                                          const std::vector<data::BillShareInput>& shares,
                                          const std::string& note = "");

    ServiceResult<int64_t> addClaimBill(std::optional<int64_t> group_id,
                                        int64_t payer_id,
                                        int64_t total_cents,
                                        const std::vector<data::BillItemInput>& items,
                                        const std::string& note = "");

    ServiceResult<bool> updateBillItemClaims(int64_t bill_id,
                                             int64_t user_id,
                                             const std::vector<int64_t>& claimed_item_ids);

    ServiceResult<bool> removeBill(int64_t bill_id);

    // Transfers & Balances
    ServiceResult<int64_t> settleTransfer(std::optional<int64_t> group_id,
                                          int64_t from_user_id,
                                          int64_t to_user_id,
                                          int64_t amount_cents,
                                          const std::string& note = "");

    ServiceResult<data::PairBalance> getPairwiseBalance(std::optional<int64_t> group_id,
                                                      int64_t user_id,
                                                      int64_t other_user_id);

    ServiceResult<std::vector<data::MemberBalance>> getGroupMemberBalances(int64_t group_id);

    ServiceResult<std::vector<SuggestedTransfer>> simplifyGroupDebts(int64_t group_id);

    // Read & query methods
    ServiceResult<data::User> getUserByUsername(const std::string& username);
    ServiceResult<std::vector<data::Group>> getUserGroups(int64_t user_id);

    ServiceResult<data::User> getUser(int64_t user_id);
    ServiceResult<data::Group> getGroup(int64_t group_id);
    ServiceResult<std::vector<data::User>> getGroupMembers(int64_t group_id);

    ServiceResult<BillDetails> getBillDetails(int64_t bill_id);
    ServiceResult<std::vector<data::Bill>> getGroupBills(int64_t group_id);
    ServiceResult<std::vector<data::Bill>> getDirectBills(int64_t user_id);

    ServiceResult<std::vector<data::Transfer>> getGroupTransfers(int64_t group_id);
    ServiceResult<std::vector<data::Transfer>> getDirectTransfers(int64_t user_id);

    struct FriendBalance {
        int64_t user_id = 0;
        std::string username;
        std::string photo_url;
        int64_t net_cents = 0;  // > 0: friend owes user; < 0: user owes friend
    };

    ServiceResult<bool> addFriend(int64_t user_id, int64_t friend_user_id);
    ServiceResult<bool> removeFriend(int64_t user_id, int64_t friend_user_id);
    ServiceResult<std::vector<FriendBalance>> getUserFriends(int64_t user_id);

private:
    sqlite3* db_ = nullptr;
};

}  // namespace split::service