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

}  // namespace

int main() {
    using namespace split::data;

    const std::filesystem::path db_path = "data/test_base.db";
    resetDatabase(db_path);

    sqlite3* db = nullptr;
    assert(sqlite3_open(db_path.c_str(), &db) == SQLITE_OK);
    execSql(db, readFile("data/schema.sql"));

    // 1. createUser (with defaults & full args)
    auto olek_id = createUser(db, "olek", "olek@example.com");
    auto anna_id = createUser(db, "anna_k", "anna@example.com", "https://img/anna.png", "Coffee lover");
    auto alex_id = createUser(db, "alex_99", "alex@example.com", "", "CS student");
    auto percent_id = createUser(db, "al%ice", "alice@example.com");  // tests LIKE wildcard escaping
    auto temp_id = createUser(db, "temp_user", "temp@example.com");

    assert(olek_id && *olek_id == 1);
    assert(anna_id && *anna_id == 2);
    assert(alex_id && *alex_id == 3);
    assert(percent_id && *percent_id == 4);
    assert(temp_id && *temp_id == 5);

    // Duplicate username & email must fail (UNIQUE constraint)
    assert(!createUser(db, "olek", "unique@example.com").has_value());
    assert(!createUser(db, "unique_user", "olek@example.com").has_value());

    // 2. userExists, isUsernameTaken, isEmailTaken
    assert(userExists(db, *olek_id));
    assert(!userExists(db, 9999));

    assert(isUsernameTaken(db, "anna_k"));
    assert(!isUsernameTaken(db, "nobody"));

    assert(isEmailTaken(db, "alex@example.com"));
    assert(!isEmailTaken(db, "nobody@example.com"));

    // 3. getUserById, getUserByUsername, getUserByEmail
    auto by_id = getUserById(db, *anna_id);
    assert(by_id.has_value());
    assert(by_id->username == "anna_k");
    assert(by_id->email == "anna@example.com");
    assert(by_id->photo_url == "https://img/anna.png");
    assert(by_id->bio == "Coffee lover");
    assert(by_id->created_at > 0);
    assert(!getUserById(db, 9999).has_value());

    auto by_username = getUserByUsername(db, "alex_99");
    assert(by_username.has_value() && by_username->id == *alex_id);
    assert(!getUserByUsername(db, "missing").has_value());

    auto by_email = getUserByEmail(db, "olek@example.com");
    assert(by_email.has_value() && by_email->id == *olek_id);
    assert(!getUserByEmail(db, "missing@example.com").has_value());

    // 4. updateUsername, updateEmail, updateProfile
    assert(updateUsername(db, *olek_id, "olek_dev"));
    assert(!isUsernameTaken(db, "olek"));
    assert(isUsernameTaken(db, "olek_dev"));
    assert(!updateUsername(db, *olek_id, "anna_k"));  // collision fails
    assert(!updateUsername(db, 9999, "ghost"));        // non-existent ID returns false

    assert(updateEmail(db, *olek_id, "olek.dev@example.com"));
    assert(!isEmailTaken(db, "olek@example.com"));
    assert(isEmailTaken(db, "olek.dev@example.com"));
    assert(!updateEmail(db, *olek_id, "anna@example.com"));  // collision fails
    assert(!updateEmail(db, 9999, "ghost@example.com"));

    assert(updateProfile(db, *olek_id, "https://img/olek.png", "Building split app in C++"));
    auto updated_olek = getUserById(db, *olek_id);
    assert(updated_olek.has_value());
    assert(updated_olek->photo_url == "https://img/olek.png");
    assert(updated_olek->bio == "Building split app in C++");
    assert(!updateProfile(db, 9999, "", ""));

    // 5. searchUsersByUsernamePrefix (including escaping '%' and limit handling)
    auto al_matches = searchUsersByUsernamePrefix(db, "al");
    // Should match "al%ice" and "alex_99" sorted ASC
    assert(al_matches.size() == 2);
    assert(al_matches[0].username == "al%ice");
    assert(al_matches[1].username == "alex_99");

    // Prefix "al%" must only match literal "al%ice", NOT "alex_99"
    auto literal_percent = searchUsersByUsernamePrefix(db, "al%");
    assert(literal_percent.size() == 1);
    assert(literal_percent[0].username == "al%ice");

    // Limit parameter
    auto limited = searchUsersByUsernamePrefix(db, "al", 1);
    assert(limited.size() == 1);
    assert(searchUsersByUsernamePrefix(db, "al", 0).empty());

    // 6. getUsersByIds
    auto batch = getUsersByIds(db, {*olek_id, *alex_id, 9999});
    assert(batch.size() == 2);
    assert(getUsersByIds(db, {}).empty());

    // 7. deleteUser (clean deletion of user with no financial records)
    assert(deleteUser(db, *temp_id));
    assert(!userExists(db, *temp_id));
    assert(!deleteUser(db, *temp_id));  // already deleted returns false

    // 8. Verify ON DELETE RESTRICT protects users referenced by bills
    execSql(db, "INSERT INTO bills (payer_id, total_cents, split_mode, note) VALUES (1, 2500, 'equal', 'Dinner');");
    assert(!deleteUser(db, *olek_id));  // blocked by bills.payer_id FOREIGN KEY ... ON DELETE RESTRICT
    assert(userExists(db, *olek_id));

    sqlite3_close(db);
    std::cout << "All 13 user methods passed! Remaining rows saved in data/test_base.db.\n";
    return 0;
}