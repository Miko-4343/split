#include "split_service.hpp"
#include "auth_crypto.hpp"
#include "data/methods/auth/auth_methods.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <utility>

namespace split::service {
namespace {

template <typename T>
ServiceResult<T> makeOk(T val) {
    return ServiceResult<T>{ServiceStatus::Ok, "", std::move(val)};
}

template <typename T>
ServiceResult<T> makeErr(ServiceStatus status, std::string msg) {
    return ServiceResult<T>{status, std::move(msg), std::nullopt};
}

}  // namespace

SplitService::SplitService(sqlite3* db) : db_(db) {}

ServiceResult<int64_t> SplitService::registerUser(const std::string& username,
                                                const std::string& email,
                                                const std::string& photo_url,
                                                const std::string& bio) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (username.empty() || email.empty()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Username and email are required");
    }
    if (data::getUserByUsername(db_, username).has_value()) {
        return makeErr<int64_t>(ServiceStatus::Conflict, "Username already exists");
    }
    if (data::getUserByEmail(db_, email).has_value()) {
        return makeErr<int64_t>(ServiceStatus::Conflict, "Email already exists");
    }

    auto id = data::createUser(db_, username, email, photo_url, bio);
    if (!id.has_value()) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Failed to insert user");
    }
    return makeOk(*id);
}

ServiceResult<int64_t> SplitService::createGroupWithCreator(const std::string& name,
                                                          int64_t creator_user_id) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (name.empty()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Group name cannot be empty");
    }
    if (!data::userExists(db_, creator_user_id)) {
        return makeErr<int64_t>(ServiceStatus::NotFound, "Creator user does not exist");
    }

    auto group_id = data::createGroup(db_, name, creator_user_id);
    if (!group_id.has_value()) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Failed to create group");
    }
    return makeOk(*group_id);
}

ServiceResult<bool> SplitService::addMemberToGroup(int64_t group_id, int64_t user_id) {
    if (!db_) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (!data::groupExists(db_, group_id)) {
        return makeErr<bool>(ServiceStatus::NotFound, "Group not found");
    }
    if (!data::userExists(db_, user_id)) {
        return makeErr<bool>(ServiceStatus::NotFound, "User not found");
    }
    if (data::isGroupMember(db_, group_id, user_id)) {
        return makeErr<bool>(ServiceStatus::Conflict, "User is already a group member");
    }
    if (!data::addGroupMember(db_, group_id, user_id)) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Failed to add group member");
    }
    return makeOk(true);
}

ServiceResult<bool> SplitService::removeMemberSafely(int64_t group_id, int64_t user_id) {
    if (!db_) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (!data::groupExists(db_, group_id)) {
        return makeErr<bool>(ServiceStatus::NotFound, "Group not found");
    }
    if (!data::isGroupMember(db_, group_id, user_id)) {
        return makeErr<bool>(ServiceStatus::NotFound, "User is not a member of the group");
    }

    const int64_t net = data::getUserNetCentsInScope(db_, group_id, user_id);
    if (net != 0) {
        return makeErr<bool>(
            ServiceStatus::Conflict,
            "Cannot remove member with unsettled group balance (" + std::to_string(net) + " cents)");
    }

    if (!data::removeGroupMember(db_, group_id, user_id)) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Failed to remove group member");
    }
    return makeOk(true);
}

ServiceResult<int64_t> SplitService::addEqualBill(std::optional<int64_t> group_id,
                                                int64_t payer_id,
                                                int64_t total_cents,
                                                const std::vector<int64_t>& participant_user_ids,
                                                const std::string& note) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (total_cents <= 0 || participant_user_ids.empty()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Invalid bill amount or participants");
    }

    auto id = data::createEqualBill(db_, group_id, payer_id, total_cents, participant_user_ids, note);
    if (!id.has_value()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput,
                                "Could not create equal bill (check users, group membership, and split)");
    }
    return makeOk(*id);
}

ServiceResult<int64_t> SplitService::addPercentBill(std::optional<int64_t> group_id,
                                                  int64_t payer_id,
                                                  int64_t total_cents,
                                                  const std::vector<data::BillShareInput>& shares,
                                                  const std::string& note) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (total_cents <= 0 || shares.empty()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Invalid bill amount or shares");
    }

    auto id = data::createPercentBill(db_, group_id, payer_id, total_cents, shares, note);
    if (!id.has_value()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput,
                                "Could not create percent bill (basis points must sum to 10000)");
    }
    return makeOk(*id);
}

ServiceResult<int64_t> SplitService::addClaimBill(std::optional<int64_t> group_id,
                                                int64_t payer_id,
                                                int64_t total_cents,
                                                const std::vector<data::BillItemInput>& items,
                                                const std::string& note) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (total_cents <= 0 || items.empty()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Invalid bill amount or items");
    }

    auto id = data::createClaimBill(db_, group_id, payer_id, total_cents, items, note);
    if (!id.has_value()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput,
                                "Could not create claim bill (item prices must match total_cents)");
    }
    return makeOk(*id);
}

ServiceResult<bool> SplitService::updateBillItemClaims(
    int64_t bill_id,
    int64_t user_id,
    const std::vector<int64_t>& claimed_item_ids) {
    if (!db_) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (bill_id <= 0 || user_id <= 0) {
        return makeErr<bool>(ServiceStatus::InvalidInput, "Invalid bill or user ID");
    }
    auto bill = data::getBillById(db_, bill_id);
    if (!bill.has_value()) {
        return makeErr<bool>(ServiceStatus::NotFound, "Bill not found");
    }
    if (bill->split_mode != data::SplitMode::Claim) {
        return makeErr<bool>(ServiceStatus::InvalidInput, "Bill is not a claim bill");
    }
    if (bill->group_id.has_value() && !data::isGroupMember(db_, *bill->group_id, user_id)) {
        return makeErr<bool>(ServiceStatus::Forbidden, "User is not a member of this group");
    }
    if (!data::updateBillItemClaims(db_, bill_id, user_id, claimed_item_ids)) {
        return makeErr<bool>(ServiceStatus::InvalidInput,
                               "Could not update claimed items (check membership and item IDs)");
    }
    return makeOk(true);
}

ServiceResult<bool> SplitService::removeBill(int64_t bill_id) {
    if (!db_) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (!data::billExists(db_, bill_id)) {
        return makeErr<bool>(ServiceStatus::NotFound, "Bill not found");
    }
    if (!data::deleteBill(db_, bill_id)) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Failed to delete bill");
    }
    return makeOk(true);
}

ServiceResult<int64_t> SplitService::settleTransfer(std::optional<int64_t> group_id,
                                                  int64_t from_user_id,
                                                  int64_t to_user_id,
                                                  int64_t amount_cents,
                                                  const std::string& note) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (amount_cents <= 0) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Transfer amount must be positive");
    }
    if (from_user_id == to_user_id) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Cannot transfer to self");
    }

    auto id = data::recordTransfer(db_, group_id, from_user_id, to_user_id, amount_cents, note);
    if (!id.has_value()) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput,
                                "Failed to record transfer (check users and group membership)");
    }
    return makeOk(*id);
}

ServiceResult<data::PairBalance> SplitService::getPairwiseBalance(std::optional<int64_t> group_id,
                                                                int64_t user_id,
                                                                int64_t other_user_id) {
    if (!db_) {
        return makeErr<data::PairBalance>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (user_id == other_user_id) {
        return makeErr<data::PairBalance>(ServiceStatus::InvalidInput, "Users must be distinct");
    }
    if (!data::userExists(db_, user_id) || !data::userExists(db_, other_user_id)) {
        return makeErr<data::PairBalance>(ServiceStatus::NotFound, "One or both users not found");
    }
    if (group_id.has_value() && !data::groupExists(db_, *group_id)) {
        return makeErr<data::PairBalance>(ServiceStatus::NotFound, "Group not found");
    }

    return makeOk(data::getPairBalance(db_, group_id, user_id, other_user_id));
}

ServiceResult<std::vector<data::MemberBalance>> SplitService::getGroupMemberBalances(
    int64_t group_id) {
    if (!db_) {
        return makeErr<std::vector<data::MemberBalance>>(ServiceStatus::DatabaseError,
                                                         "Database handle is null");
    }
    if (!data::groupExists(db_, group_id)) {
        return makeErr<std::vector<data::MemberBalance>>(ServiceStatus::NotFound, "Group not found");
    }

    return makeOk(data::getGroupBalances(db_, group_id));
}

ServiceResult<std::vector<SuggestedTransfer>> SplitService::simplifyGroupDebts(int64_t group_id) {
    auto balances_res = getGroupMemberBalances(group_id);
    if (!balances_res.ok()) {
        return makeErr<std::vector<SuggestedTransfer>>(balances_res.status, balances_res.error);
    }

    // In ledger_methods: net_cents > 0 means user is owed money (creditor);
    // net_cents < 0 means user owes money (debtor).
    struct Party {
        int64_t user_id;
        int64_t cents;
    };

    std::vector<Party> debtors;    // positive magnitude of owed amount
    std::vector<Party> creditors;  // positive magnitude of owed-to amount

    for (const auto& m : *balances_res.value) {
        if (m.net_cents < 0) {
            debtors.push_back({m.user_id, -m.net_cents});
        } else if (m.net_cents > 0) {
            creditors.push_back({m.user_id, m.net_cents});
        }
    }

    std::sort(debtors.begin(), debtors.end(),
              [](const Party& a, const Party& b) { return a.cents > b.cents; });
    std::sort(creditors.begin(), creditors.end(),
              [](const Party& a, const Party& b) { return a.cents > b.cents; });

    std::vector<SuggestedTransfer> plan;
    size_t i = 0;
    size_t j = 0;
    while (i < debtors.size() && j < creditors.size()) {
        const int64_t amt = std::min(debtors[i].cents, creditors[j].cents);
        if (amt > 0) {
            plan.push_back(SuggestedTransfer{debtors[i].user_id, creditors[j].user_id, amt});
            debtors[i].cents -= amt;
            creditors[j].cents -= amt;
        }
        if (debtors[i].cents == 0) {
            ++i;
        }
        if (creditors[j].cents == 0) {
            ++j;
        }
    }

    return makeOk(std::move(plan));
}

ServiceResult<data::User> SplitService::getUser(int64_t user_id) {
    if (!db_) {
        return makeErr<data::User>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (user_id <= 0) {
        return makeErr<data::User>(ServiceStatus::InvalidInput, "Invalid user ID");
    }
    auto user = data::getUserById(db_, user_id);
    if (!user.has_value()) {
        return makeErr<data::User>(ServiceStatus::NotFound, "User not found");
    }
    return makeOk(*user);
}

ServiceResult<data::Group> SplitService::getGroup(int64_t group_id) {
    if (!db_) {
        return makeErr<data::Group>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (group_id <= 0) {
        return makeErr<data::Group>(ServiceStatus::InvalidInput, "Invalid group ID");
    }
    auto grp = data::getGroupById(db_, group_id);
    if (!grp.has_value()) {
        return makeErr<data::Group>(ServiceStatus::NotFound, "Group not found");
    }
    return makeOk(*grp);
}

ServiceResult<std::vector<data::User>> SplitService::getGroupMembers(int64_t group_id) {
    if (!db_) {
        return makeErr<std::vector<data::User>>(ServiceStatus::DatabaseError,
                                                "Database handle is null");
    }
    if (group_id <= 0) {
        return makeErr<std::vector<data::User>>(ServiceStatus::InvalidInput, "Invalid group ID");
    }
    if (!data::groupExists(db_, group_id)) {
        return makeErr<std::vector<data::User>>(ServiceStatus::NotFound, "Group not found");
    }
    return makeOk(data::listGroupMembers(db_, group_id));
}

ServiceResult<SplitService::BillDetails> SplitService::getBillDetails(int64_t bill_id) {
    if (!db_) {
        return makeErr<SplitService::BillDetails>(ServiceStatus::DatabaseError,
                                                  "Database handle is null");
    }
    if (bill_id <= 0) {
        return makeErr<SplitService::BillDetails>(ServiceStatus::InvalidInput, "Invalid bill ID");
    }
    auto bill = data::getBillById(db_, bill_id);
    if (!bill.has_value()) {
        return makeErr<SplitService::BillDetails>(ServiceStatus::NotFound, "Bill not found");
    }

    BillDetails details;
    details.bill = *bill;
    if (bill->split_mode == data::SplitMode::Percent) {
        details.shares = data::getBillShares(db_, bill_id);
    } else if (bill->split_mode == data::SplitMode::Claim) {
        details.items = data::getBillItemsWithClaims(db_, bill_id);
    }
    details.charges = data::getBillCharges(db_, bill_id);
    return makeOk(std::move(details));
}

ServiceResult<std::vector<data::Bill>> SplitService::getGroupBills(int64_t group_id) {
    if (!db_) {
        return makeErr<std::vector<data::Bill>>(ServiceStatus::DatabaseError,
                                                "Database handle is null");
    }
    if (group_id <= 0) {
        return makeErr<std::vector<data::Bill>>(ServiceStatus::InvalidInput, "Invalid group ID");
    }
    if (!data::groupExists(db_, group_id)) {
        return makeErr<std::vector<data::Bill>>(ServiceStatus::NotFound, "Group not found");
    }
    return makeOk(data::listGroupBills(db_, group_id));
}

ServiceResult<std::vector<data::Bill>> SplitService::getDirectBills(int64_t user_id) {
    if (!db_) {
        return makeErr<std::vector<data::Bill>>(ServiceStatus::DatabaseError,
                                                "Database handle is null");
    }
    if (user_id <= 0) {
        return makeErr<std::vector<data::Bill>>(ServiceStatus::InvalidInput, "Invalid user ID");
    }
    if (!data::userExists(db_, user_id)) {
        return makeErr<std::vector<data::Bill>>(ServiceStatus::NotFound, "User not found");
    }
    return makeOk(data::listDirectBillsForUser(db_, user_id));
}

ServiceResult<std::vector<data::Transfer>> SplitService::getGroupTransfers(int64_t group_id) {
    if (!db_) {
        return makeErr<std::vector<data::Transfer>>(ServiceStatus::DatabaseError,
                                                    "Database handle is null");
    }
    if (group_id <= 0) {
        return makeErr<std::vector<data::Transfer>>(ServiceStatus::InvalidInput, "Invalid group ID");
    }
    if (!data::groupExists(db_, group_id)) {
        return makeErr<std::vector<data::Transfer>>(ServiceStatus::NotFound, "Group not found");
    }
    return makeOk(data::listGroupTransfers(db_, group_id));
}

ServiceResult<std::vector<data::Transfer>> SplitService::getDirectTransfers(int64_t user_id) {
    if (!db_) {
        return makeErr<std::vector<data::Transfer>>(ServiceStatus::DatabaseError,
                                                    "Database handle is null");
    }
    if (user_id <= 0) {
        return makeErr<std::vector<data::Transfer>>(ServiceStatus::InvalidInput, "Invalid user ID");
    }
    if (!data::userExists(db_, user_id)) {
        return makeErr<std::vector<data::Transfer>>(ServiceStatus::NotFound, "User not found");
    }
    return makeOk(data::listDirectTransfersForUser(db_, user_id));
}

ServiceResult<data::User> SplitService::getUserByUsername(const std::string& username) {
    if (!db_) {
        return makeErr<data::User>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (username.empty()) {
        return makeErr<data::User>(ServiceStatus::InvalidInput, "Username cannot be empty");
    }
    auto user = data::getUserByUsername(db_, username);
    if (!user.has_value()) {
        return makeErr<data::User>(ServiceStatus::NotFound, "User not found");
    }
    return makeOk(*user);
}

ServiceResult<std::vector<data::Group>> SplitService::getUserGroups(int64_t user_id) {
    if (!db_) {
        return makeErr<std::vector<data::Group>>(ServiceStatus::DatabaseError,
                                                 "Database handle is null");
    }
    if (user_id <= 0) {
        return makeErr<std::vector<data::Group>>(ServiceStatus::InvalidInput, "Invalid user ID");
    }
    if (!data::userExists(db_, user_id)) {
        return makeErr<std::vector<data::Group>>(ServiceStatus::NotFound, "User not found");
    }
    return makeOk(data::listUserGroups(db_, user_id));
}

ServiceResult<AuthSession> SplitService::registerWithPassword(const std::string& username,
                                                              const std::string& email,
                                                              const std::string& password,
                                                              const std::string& photo_url,
                                                              const std::string& bio) {
    if (!db_) {
        return makeErr<AuthSession>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (password.size() < 8) {
        return makeErr<AuthSession>(ServiceStatus::InvalidInput,
                                    "Password must be at least 8 characters");
    }

    auto user_res = registerUser(username, email, photo_url, bio);
    if (!user_res.ok()) {
        return makeErr<AuthSession>(user_res.status, user_res.error);
    }

    const std::string pw_hash = crypto::hashPassword(password);
    const std::string token = crypto::generateSessionToken();
    if (pw_hash.empty() || token.empty() ||
        !data::setUserPasswordHash(db_, *user_res.value, pw_hash)) {
        return makeErr<AuthSession>(ServiceStatus::DatabaseError, "Failed to secure credentials");
    }

    const int64_t expires_at = static_cast<int64_t>(std::time(nullptr)) + 30LL * 24 * 3600;
    if (!data::createSession(db_, token, *user_res.value, expires_at)) {
        return makeErr<AuthSession>(ServiceStatus::DatabaseError, "Failed to create session");
    }

    return makeOk(AuthSession{*user_res.value, token});
}

ServiceResult<AuthSession> SplitService::loginWithPassword(const std::string& login,
                                                           const std::string& password) {
    if (!db_) {
        return makeErr<AuthSession>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (login.empty() || password.empty()) {
        return makeErr<AuthSession>(ServiceStatus::InvalidInput, "Login and password required");
    }

    auto auth = data::getAuthByLogin(db_, login);
    if (!auth.has_value() || !crypto::verifyPassword(password, auth->password_hash)) {
        return makeErr<AuthSession>(ServiceStatus::Unauthorized, "Invalid credentials");
    }

    const std::string token = crypto::generateSessionToken();
    const int64_t expires_at = static_cast<int64_t>(std::time(nullptr)) + 30LL * 24 * 3600;
    if (token.empty() || !data::createSession(db_, token, auth->user_id, expires_at)) {
        return makeErr<AuthSession>(ServiceStatus::DatabaseError, "Failed to create session");
    }

    return makeOk(AuthSession{auth->user_id, token});
}

ServiceResult<int64_t> SplitService::authenticateToken(const std::string& token) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (token.empty()) {
        return makeErr<int64_t>(ServiceStatus::Unauthorized, "Missing bearer token");
    }
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    auto uid = data::getUserIdBySessionToken(db_, token, now);
    if (!uid.has_value()) {
        return makeErr<int64_t>(ServiceStatus::Unauthorized, "Invalid or expired token");
    }
    return makeOk(*uid);
}

ServiceResult<bool> SplitService::logoutToken(const std::string& token) {
    if (!db_) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    data::deleteSession(db_, token);
    return makeOk(true);
}

ServiceResult<int64_t> SplitService::sendReminder(int64_t from_user_id, int64_t to_user_id,
                                                  int64_t amount_cents, const std::string& note) {
    if (!db_) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (from_user_id <= 0 || to_user_id <= 0 || amount_cents < 0 || note.size() > 500) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "Invalid reminder");
    }
    if (from_user_id == to_user_id) {
        return makeErr<int64_t>(ServiceStatus::InvalidInput, "You can't remind yourself");
    }
    auto to_user = data::getUserById(db_, to_user_id);
    if (!to_user) {
        return makeErr<int64_t>(ServiceStatus::NotFound, "User not found");
    }
    if (!data::usersShareGroup(db_, from_user_id, to_user_id) &&
        !data::areFriends(db_, from_user_id, to_user_id)) {
        return makeErr<int64_t>(ServiceStatus::Forbidden,
                                "You can only remind people you share a group with or are friends with");
    }
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    if (auto last = data::lastReminderAt(db_, from_user_id, to_user_id);
        last && now - *last < kReminderCooldownSeconds) {
        const int64_t mins = (kReminderCooldownSeconds - (now - *last) + 59) / 60;
        return makeErr<int64_t>(ServiceStatus::Conflict,
                                "You already reminded " + to_user->username + " recently. Try again in " +
                                    std::to_string(mins) + (mins == 1 ? " minute." : " minutes."));
    }
    auto id = data::createReminder(db_, from_user_id, to_user_id, amount_cents, note);
    if (!id) {
        return makeErr<int64_t>(ServiceStatus::DatabaseError, "Failed to send the reminder");
    }
    return makeOk(*id);
}

ServiceResult<std::vector<data::Reminder>> SplitService::getRecentReminders(int64_t user_id) {
    if (!db_) {
        return makeErr<std::vector<data::Reminder>>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    const int64_t since = static_cast<int64_t>(std::time(nullptr)) - kReminderVisibleSeconds;
    return makeOk(data::listRecentRemindersTo(db_, user_id, since));
}

ServiceResult<std::vector<data::PaymentRecord>> SplitService::getPayments(int64_t user_id, int64_t limit) {
    if (!db_) {
        return makeErr<std::vector<data::PaymentRecord>>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (!data::userExists(db_, user_id)) {
        return makeErr<std::vector<data::PaymentRecord>>(ServiceStatus::NotFound, "User not found");
    }
    return makeOk(data::listPaymentsForUser(db_, user_id, limit > 0 ? limit : 200));
}

bool SplitService::isMemberOfGroup(int64_t group_id, int64_t user_id) {
    if (!db_ || group_id <= 0 || user_id <= 0) {
        return false;
    }
    return data::isGroupMember(db_, group_id, user_id);
}

ServiceResult<bool> SplitService::addFriend(int64_t user_id, int64_t friend_user_id) {
    if (!db_) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (user_id <= 0 || friend_user_id <= 0) {
        return makeErr<bool>(ServiceStatus::InvalidInput, "Invalid user ID");
    }
    if (user_id == friend_user_id) {
        return makeErr<bool>(ServiceStatus::InvalidInput, "Cannot add yourself as a friend");
    }
    if (!data::userExists(db_, user_id) || !data::userExists(db_, friend_user_id)) {
        return makeErr<bool>(ServiceStatus::NotFound, "User not found");
    }
    if (data::areFriends(db_, user_id, friend_user_id)) {
        return makeErr<bool>(ServiceStatus::Conflict, "Already friends");
    }
    if (!data::addFriendship(db_, user_id, friend_user_id)) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Failed to add friend");
    }
    return makeOk(true);
}

ServiceResult<bool> SplitService::removeFriend(int64_t user_id, int64_t friend_user_id) {
    if (!db_) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (user_id <= 0 || friend_user_id <= 0 || user_id == friend_user_id) {
        return makeErr<bool>(ServiceStatus::InvalidInput, "Invalid user ID");
    }
    if (!data::areFriends(db_, user_id, friend_user_id)) {
        return makeErr<bool>(ServiceStatus::NotFound, "Friendship not found");
    }

    const int64_t direct_net = data::getPairwiseNetCents(db_, std::nullopt, user_id, friend_user_id);
    if (direct_net != 0) {
        return makeErr<bool>(ServiceStatus::Conflict, "Settle direct balance before removing friend");
    }

    if (!data::removeFriendship(db_, user_id, friend_user_id)) {
        return makeErr<bool>(ServiceStatus::DatabaseError, "Failed to remove friend");
    }
    return makeOk(true);
}

ServiceResult<std::vector<SplitService::FriendBalance>> SplitService::getUserFriends(int64_t user_id) {
    if (!db_) {
        return makeErr<std::vector<FriendBalance>>(ServiceStatus::DatabaseError, "Database handle is null");
    }
    if (user_id <= 0) {
        return makeErr<std::vector<FriendBalance>>(ServiceStatus::InvalidInput, "Invalid user ID");
    }
    if (!data::userExists(db_, user_id)) {
        return makeErr<std::vector<FriendBalance>>(ServiceStatus::NotFound, "User not found");
    }

    const auto users = data::listFriendsForUser(db_, user_id);
    std::vector<FriendBalance> out;
    out.reserve(users.size());
    for (const auto& u : users) {
        const int64_t net = data::getPairwiseNetCents(db_, std::nullopt, user_id, u.id);
        out.push_back(FriendBalance{u.id, u.username, u.photo_url, net});
    }
    return makeOk(std::move(out));
}

}  // namespace split::service