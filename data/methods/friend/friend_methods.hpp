#pragma once

#include "data/methods/user/user_methods.hpp"

#include <sqlite3.h>
#include <cstdint>
#include <vector>

namespace split::data {

bool addFriendship(sqlite3* db, int64_t user_a_id, int64_t user_b_id);
bool removeFriendship(sqlite3* db, int64_t user_a_id, int64_t user_b_id);
bool areFriends(sqlite3* db, int64_t user_a_id, int64_t user_b_id);
std::vector<User> listFriendsForUser(sqlite3* db, int64_t user_id);

}  // namespace split::data