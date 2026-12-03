#pragma once

#include <sqlite3.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::data {

struct User {
    int64_t id = 0;
    std::string username;
    std::string email;
    std::string photo_url;
    std::string bio;
    int64_t created_at = 0;
};

// Write / mutation methods (return std::nullopt or false on SQL/constraint failure)
std::optional<int64_t> createUser(sqlite3* db,
                                  const std::string& username,
                                  const std::string& email,
                                  const std::string& photo_url = "",
                                  const std::string& bio = "");

bool updateUsername(sqlite3* db, int64_t user_id, const std::string& new_username);
bool updateEmail(sqlite3* db, int64_t user_id, const std::string& new_email);
bool updateProfile(sqlite3* db, int64_t user_id, const std::string& photo_url, const std::string& bio);
bool deleteUser(sqlite3* db, int64_t user_id);

// Read / lookup methods
std::optional<User> getUserById(sqlite3* db, int64_t user_id);
std::optional<User> getUserByUsername(sqlite3* db, const std::string& username);
std::optional<User> getUserByEmail(sqlite3* db, const std::string& email);
std::vector<User> searchUsersByUsernamePrefix(sqlite3* db, const std::string& prefix, int limit = 20);
std::vector<User> getUsersByIds(sqlite3* db, const std::vector<int64_t>& user_ids);

// Existence / uniqueness helpers
bool userExists(sqlite3* db, int64_t user_id);
bool isUsernameTaken(sqlite3* db, const std::string& username);
bool isEmailTaken(sqlite3* db, const std::string& email);

}  // namespace split::data