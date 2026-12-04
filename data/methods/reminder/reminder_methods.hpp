#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::data {

struct Reminder {
    int64_t id = 0;
    int64_t from_user_id = 0;
    std::string from_username;
    int64_t to_user_id = 0;
    int64_t amount_cents = 0;
    std::string note;
    int64_t created_at = 0;
};

std::optional<int64_t> createReminder(sqlite3* db, int64_t from_user_id, int64_t to_user_id,
                                      int64_t amount_cents, const std::string& note);
// When `from` last reminded `to`, if ever.
std::optional<int64_t> lastReminderAt(sqlite3* db, int64_t from_user_id, int64_t to_user_id);
// The newest reminder from each sender to `to_user_id` since `since_ts`, newest first.
std::vector<Reminder> listRecentRemindersTo(sqlite3* db, int64_t to_user_id, int64_t since_ts);
// True if both users are members of at least one common group.
bool usersShareGroup(sqlite3* db, int64_t user_a_id, int64_t user_b_id);

}  // namespace split::data
