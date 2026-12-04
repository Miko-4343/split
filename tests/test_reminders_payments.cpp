#include "data/methods/sqlite_helpers.hpp"
#include "service/split_service.hpp"

#include <sqlite3.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using split::service::ServiceStatus;
using split::service::SplitService;

namespace {

void execSql(sqlite3* db, const std::string& sql) {
    char* err = nullptr;
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
        std::cerr << "SQL error: " << (err ? err : "unknown") << "\n";
        sqlite3_free(err);
        std::exit(1);
    }
}

std::string readFile(const std::string& path) {
    std::ifstream f(path);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

}  // namespace

int main() {
    const auto db_path = std::filesystem::temp_directory_path() / "split_test_reminders.db";
    std::filesystem::remove(db_path);
    sqlite3* db = nullptr;
    assert(sqlite3_open(db_path.c_str(), &db) == SQLITE_OK);
    assert(split::data::detail::configureDatabase(db));
    execSql(db, readFile("data/schema.sql"));
    SplitService svc(db);

    const int64_t ana = *svc.registerUser("ana", "ana@example.com").value;
    const int64_t bob = *svc.registerUser("bob", "bob@example.com").value;
    const int64_t cid = *svc.registerUser("cid", "cid@example.com").value;   // a stranger
    const int64_t dan = *svc.registerUser("dan", "dan@example.com").value;   // ana's friend
    const int64_t trip = *svc.createGroupWithCreator("Ski Trip", ana).value;
    const int64_t flat = *svc.createGroupWithCreator("Flat", ana).value;
    assert(svc.addMemberToGroup(trip, bob).ok());
    assert(svc.addMemberToGroup(flat, bob).ok());
    assert(svc.addFriend(ana, dan).ok());

    // ---- reminders ----
    assert(svc.sendReminder(ana, ana, 100, "").status == ServiceStatus::InvalidInput);
    assert(svc.sendReminder(ana, cid, 100, "").status == ServiceStatus::Forbidden);   // no shared group, not friends
    assert(svc.sendReminder(ana, 9999, 100, "").status == ServiceStatus::NotFound);

    auto first = svc.sendReminder(ana, bob, 4500, "Ski chalet");
    assert(first.ok());
    auto again = svc.sendReminder(ana, bob, 4500, "");
    assert(!again.ok() && again.status == ServiceStatus::Conflict);
    assert(again.error.find("bob") != std::string::npos);
    assert(svc.sendReminder(ana, dan, 0, "").ok());                                     // friends is enough

    auto inbox = svc.getRecentReminders(bob);
    assert(inbox.ok() && inbox.value->size() == 1);
    assert(inbox.value->front().from_username == "ana");
    assert(inbox.value->front().amount_cents == 4500);
    assert(inbox.value->front().note == "Ski chalet");
    assert(svc.getRecentReminders(ana).value->empty());

    // After the cooldown a new reminder is allowed, and only the newest per sender is listed.
    execSql(db, "UPDATE reminders SET created_at = created_at - 7200;");
    assert(svc.sendReminder(ana, bob, 6000, "Updated").ok());
    inbox = svc.getRecentReminders(bob);
    assert(inbox.value->size() == 1 && inbox.value->front().amount_cents == 6000);

    // Old reminders (over a week) drop off.
    execSql(db, "UPDATE reminders SET created_at = created_at - 8 * 86400;");
    assert(svc.getRecentReminders(bob).value->empty());

    // ---- payments across groups and direct ----
    assert(svc.settleTransfer(trip, bob, ana, 4500, "Settle up").ok());
    assert(svc.settleTransfer(flat, ana, bob, 1200, "Settle up").ok());
    assert(svc.settleTransfer(std::nullopt, dan, ana, 300, "Coffee").ok());
    assert(svc.settleTransfer(trip, bob, ana, 100, "not ana's? yes it is").ok());

    auto pays = svc.getPayments(ana);
    assert(pays.ok() && pays.value->size() == 4);
    // newest first, with names and group names
    const auto& newest = pays.value->front();
    assert(newest.from_username == "bob" && newest.to_username == "ana" && newest.group_name == "Ski Trip");
    bool saw_direct = false, saw_flat = false;
    for (const auto& p : *pays.value) {
        if (p.transfer.note == "Coffee") {
            saw_direct = p.group_name.empty() && p.from_username == "dan";
        }
        if (p.group_name == "Flat") {
            saw_flat = p.from_username == "ana" && p.transfer.amount_cents == 1200;
        }
        assert(p.transfer.created_at > 0);
    }
    assert(saw_direct && saw_flat);
    assert(svc.getPayments(cid).value->empty());
    assert(svc.getPayments(9999).status == ServiceStatus::NotFound);

    sqlite3_close(db);
    std::filesystem::remove(db_path);
    std::cout << "test_reminders_payments: all tests passed\n";
    return 0;
}
