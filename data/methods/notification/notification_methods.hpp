#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::data {

// kind: "expense"  - actor added a bill you're part of (amount = what you owe, 0 for claim bills)
//       "claim"    - actor claimed items on your bill (amount = what they now owe you)
//       "payment"  - actor recorded payments with you (amount > 0: you received, < 0: you paid)
//       "reminder" - actor reminded you that you owe them (amount)
struct Notification {
    int64_t id = 0;
    int64_t user_id = 0;
    int64_t actor_id = 0;
    std::string actor_username;
    std::string kind;
    std::optional<int64_t> group_id;
    std::string group_name;
    std::optional<int64_t> bill_id;
    std::string bill_note;
    int64_t amount_cents = 0;
    std::string note;
    int64_t created_at = 0;
    bool read = false;
};

std::optional<int64_t> createNotification(sqlite3* db, int64_t user_id, int64_t actor_id,
                                          const std::string& kind, std::optional<int64_t> group_id,
                                          std::optional<int64_t> bill_id, int64_t amount_cents,
                                          const std::string& note);

// Finds the user's newest notification of this kind from this actor (and bill,
// when given) created at or after since_ts, so repeated events can be merged
// into it instead of piling up.
std::optional<int64_t> findRecentNotification(sqlite3* db, int64_t user_id, int64_t actor_id,
                                              const std::string& kind,
                                              std::optional<int64_t> bill_id, int64_t since_ts);

// Changes a merged notification's amount (add_cents or set) and marks it new again.
bool bumpNotification(sqlite3* db, int64_t id, int64_t amount_cents, bool add);

std::vector<Notification> listNotifications(sqlite3* db, int64_t user_id, int64_t limit);
int64_t countUnreadNotifications(sqlite3* db, int64_t user_id);
bool markNotificationsRead(sqlite3* db, int64_t user_id);

}  // namespace split::data
