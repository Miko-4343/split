#pragma once

#include "data/methods/user/user_methods.hpp"

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::data {

struct Group {
    int64_t id = 0;
    std::string name;
    int64_t created_at = 0;
};

struct GroupMember {
    int64_t group_id = 0;
    int64_t user_id = 0;
    int64_t joined_at = 0;
};

// Group CRUD
std::optional<int64_t> createGroup(sqlite3* db,
                                   const std::string& name,
                                   std::optional<int64_t> creator_user_id = std::nullopt);
bool renameGroup(sqlite3* db, int64_t group_id, const std::string& new_name);
bool deleteGroup(sqlite3* db, int64_t group_id);

std::optional<Group> getGroupById(sqlite3* db, int64_t group_id);
bool groupExists(sqlite3* db, int64_t group_id);

// Group membership CRUD & queries
bool addGroupMember(sqlite3* db, int64_t group_id, int64_t user_id);
bool removeGroupMember(sqlite3* db, int64_t group_id, int64_t user_id);
bool isGroupMember(sqlite3* db, int64_t group_id, int64_t user_id);
int64_t getGroupMemberCount(sqlite3* db, int64_t group_id);

std::vector<User> listGroupMembers(sqlite3* db, int64_t group_id);
std::vector<Group> listUserGroups(sqlite3* db, int64_t user_id);

}  // namespace split::data