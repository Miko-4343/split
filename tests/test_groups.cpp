#include "data/methods/group/group_methods.hpp"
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

    // Seed users
    auto olek_id = createUser(db, "olek", "olek@example.com");
    auto anna_id = createUser(db, "anna", "anna@example.com");
    auto alex_id = createUser(db, "alex", "alex@example.com");
    auto temp_user_id = createUser(db, "temp", "temp@example.com");
    assert(olek_id && anna_id && alex_id && temp_user_id);

    // 1. createGroup (with creator, without creator, empty name, invalid creator rollback)
    auto busan_id = createGroup(db, "Busan Trip", *olek_id);
    assert(busan_id.has_value() && *busan_id == 1);
    assert(isGroupMember(db, *busan_id, *olek_id));
    assert(getGroupMemberCount(db, *busan_id) == 1);

    auto empty_group_id = createGroup(db, "Dorm Groceries");  // no initial creator
    assert(empty_group_id.has_value() && *empty_group_id == 2);
    assert(getGroupMemberCount(db, *empty_group_id) == 0);

    auto throwaway_group_id = createGroup(db, "Temporary Group", *anna_id);
    assert(throwaway_group_id.has_value() && *throwaway_group_id == 3);

    // Validation & atomic rollback checks
    assert(!createGroup(db, "").has_value());
    assert(!createGroup(db, "Broken Group", 9999).has_value());  // non-existent creator rolls back group insert
    assert(!groupExists(db, 4));

    // 2. getGroupById & groupExists
    assert(groupExists(db, *busan_id));
    assert(!groupExists(db, 9999));

    auto busan = getGroupById(db, *busan_id);
    assert(busan.has_value());
    assert(busan->name == "Busan Trip");
    assert(busan->created_at > 0);
    assert(!getGroupById(db, 9999).has_value());

    // 3. renameGroup
    assert(renameGroup(db, *busan_id, "Busan Weekend 2026"));
    busan = getGroupById(db, *busan_id);
    assert(busan.has_value() && busan->name == "Busan Weekend 2026");
    assert(!renameGroup(db, *busan_id, ""));       // empty name rejected
    assert(!renameGroup(db, 9999, "Ghost Group")); // missing ID returns false

    // 4. addGroupMember, isGroupMember, getGroupMemberCount
    assert(addGroupMember(db, *busan_id, *anna_id));
    assert(addGroupMember(db, *busan_id, *alex_id));
    assert(addGroupMember(db, *busan_id, *temp_user_id));

    assert(!addGroupMember(db, *busan_id, *anna_id));  // duplicate PK (group_id, user_id) fails
    assert(!addGroupMember(db, *busan_id, 9999));      // invalid user_id FK fails
    assert(!addGroupMember(db, 9999, *olek_id));       // invalid group_id FK fails

    assert(isGroupMember(db, *busan_id, *anna_id));
    assert(!isGroupMember(db, *empty_group_id, *anna_id));
    assert(getGroupMemberCount(db, *busan_id) == 4);

    // 5. listGroupMembers
    auto members = listGroupMembers(db, *busan_id);
    assert(members.size() == 4);
    assert(members[0].username == "olek");
    assert(members[1].username == "anna");
    assert(members[2].username == "alex");
    assert(members[3].username == "temp");
    assert(listGroupMembers(db, 9999).empty());

    // 6. listUserGroups
    assert(addGroupMember(db, *empty_group_id, *anna_id));
    auto annas_groups = listUserGroups(db, *anna_id);
    assert(annas_groups.size() == 3);  // Busan Weekend 2026, Temporary Group, Dorm Groceries
    assert(listUserGroups(db, 9999).empty());

    // 7. removeGroupMember & ON DELETE CASCADE on user deletion
    assert(removeGroupMember(db, *busan_id, *alex_id));
    assert(!isGroupMember(db, *busan_id, *alex_id));
    assert(!removeGroupMember(db, *busan_id, *alex_id));  // already removed
    assert(getGroupMemberCount(db, *busan_id) == 3);

    // Deleting temp_user cascades to group_members
    assert(deleteUser(db, *temp_user_id));
    assert(!isGroupMember(db, *busan_id, *temp_user_id));
    assert(getGroupMemberCount(db, *busan_id) == 2);

    // 8. deleteGroup (cascades group_members + group bills)
    execSql(db, "INSERT INTO bills (group_id, payer_id, total_cents, split_mode, note) "
                "VALUES (3, 2, 1500, 'equal', 'Snacks');");
    assert(deleteGroup(db, *throwaway_group_id));
    assert(!groupExists(db, *throwaway_group_id));
    assert(!isGroupMember(db, *throwaway_group_id, *anna_id));
    assert(!deleteGroup(db, *throwaway_group_id));  // already deleted

    sqlite3_close(db);
    std::cout << "All 11 group methods passed! Remaining rows saved in data/test_base.db.\n";
    return 0;
}