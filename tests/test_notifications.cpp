#include "data/methods/bill/bill_methods.hpp"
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

const split::data::Notification& latest(SplitService& svc, int64_t uid) {
    static std::vector<split::data::Notification> keep;
    keep = *svc.getNotifications(uid).value;
    assert(!keep.empty());
    return keep.front();
}

}  // namespace

int main() {
    const auto db_path = std::filesystem::temp_directory_path() / "split_test_notifications.db";
    std::filesystem::remove(db_path);
    sqlite3* db = nullptr;
    assert(sqlite3_open(db_path.c_str(), &db) == SQLITE_OK);
    assert(split::data::detail::configureDatabase(db));
    execSql(db, readFile("data/schema.sql"));
    SplitService svc(db);

    const int64_t ana = *svc.registerUser("ana", "ana@example.com").value;
    const int64_t bob = *svc.registerUser("bob", "bob@example.com").value;
    const int64_t cid = *svc.registerUser("cid", "cid@example.com").value;
    const int64_t dan = *svc.registerUser("dan", "dan@example.com").value;
    const int64_t trip = *svc.createGroupWithCreator("Weekend trip", ana).value;
    for (int64_t u : {bob, cid, dan}) assert(svc.addMemberToGroup(trip, u).ok());

    // ---- new even-split expense: only the people who owe get it, with their amount ----
    auto gas = svc.addEqualBill(trip, ana, 1000, {ana, bob, cid}, "Firewood");
    assert(gas.ok());
    svc.notifyBillCreated(*gas.value, ana);
    assert(svc.unreadNotificationCount(bob) == 1);
    assert(svc.unreadNotificationCount(cid) == 1);
    assert(svc.unreadNotificationCount(dan) == 0);   // not part of it
    assert(svc.unreadNotificationCount(ana) == 0);   // not for your own actions
    {
        const auto& n = latest(svc, bob);
        assert(n.kind == "expense" && n.actor_username == "ana" && n.bill_note == "Firewood");
        assert(n.group_name == "Weekend trip" && (n.amount_cents == 333 || n.amount_cents == 334));
        assert(!n.read);
    }

    // ---- claim bill: every member hears about it (they still have to claim) ----
    std::vector<split::data::BillItemInput> items = {{"Beer", 410, {}}, {"Pizza", 900, {ana}}};
    auto groc = svc.addClaimBill(trip, ana, 1310, items, "Groceries");
    assert(groc.ok());
    svc.notifyBillCreated(*groc.value, ana);
    assert(svc.unreadNotificationCount(dan) == 1);
    assert(latest(svc, dan).amount_cents == 0);

    // ---- claims: the payer is told, and repeated changes update one entry ----
    auto bill = *svc.getBillDetails(*groc.value).value;
    const int64_t beer = bill.items[0].id, pizza = bill.items[1].id;
    assert(svc.updateBillItemClaims(*groc.value, bob, {beer}).ok());
    svc.notifyClaimsChanged(*groc.value, bob);
    assert(svc.updateBillItemClaims(*groc.value, bob, {beer, pizza}).ok());   // shares the pizza
    svc.notifyClaimsChanged(*groc.value, bob);
    {
        auto list = *svc.getNotifications(ana).value;
        assert(list.size() == 1 && list[0].kind == "claim" && list[0].actor_username == "bob");
        assert(list[0].amount_cents == 410 + 450);   // beer + half the pizza
    }
    assert(svc.updateBillItemClaims(*groc.value, ana, {pizza}).ok());   // payer claiming: no notification
    svc.notifyClaimsChanged(*groc.value, ana);
    assert(svc.getNotifications(ana).value->size() == 1);

    // ---- read state ----
    assert(svc.markNotificationsRead(bob).ok());
    assert(svc.unreadNotificationCount(bob) == 0);
    assert(latest(svc, bob).read);

    // ---- payments: one settle-up (several transfers) becomes one net entry ----
    assert(svc.settleTransfer(trip, bob, ana, 1500, "Settle up").ok());
    svc.notifyTransfer(trip, bob, bob, ana, 1500);
    assert(svc.settleTransfer(trip, ana, bob, 300, "Settle up").ok());   // opposite direction, recorded by bob
    svc.notifyTransfer(trip, bob, ana, bob, 300);
    {
        auto list = *svc.getNotifications(ana).value;
        assert(list.front().kind == "payment" && list.front().amount_cents == 1200);
        assert(svc.getNotifications(bob).value->front().kind != "payment");   // bob did it himself
    }

    // ---- reminders show up too ----
    assert(svc.sendReminder(ana, cid, 333, "Firewood money").ok());
    assert(latest(svc, cid).kind == "reminder" && latest(svc, cid).note == "Firewood money");

    // ---- add a missing item ----
    const int64_t total_before = svc.getBillDetails(*groc.value).value->bill.total_cents;
    assert(svc.addClaimItem(*groc.value, dan, "  Chips ", 250, true).ok());
    {
        auto d = *svc.getBillDetails(*groc.value).value;
        assert(d.bill.total_cents == total_before + 250);
        assert(d.items.back().name == "Chips" && d.items.back().claimant_user_ids == std::vector<int64_t>{dan});
        int64_t dan_owes = 0;
        for (const auto& ch : d.charges) if (ch.borrower_id == dan) dan_owes += ch.amount_cents;
        assert(dan_owes == 250);
    }
    assert(svc.addClaimItem(*groc.value, bob, "Ice", 150, false).ok());   // added, not claimed
    assert(svc.getBillDetails(*groc.value).value->items.back().claimant_user_ids.empty());
    assert(svc.addClaimItem(*groc.value, bob, "", 150, false).status == ServiceStatus::InvalidInput);
    assert(svc.addClaimItem(*groc.value, bob, "Ice", 0, false).status == ServiceStatus::InvalidInput);
    assert(svc.addClaimItem(*gas.value, bob, "Ice", 150, false).status == ServiceStatus::InvalidInput);
    const int64_t eve = *svc.registerUser("eve", "eve@example.com").value;
    assert(svc.addClaimItem(*groc.value, eve, "Ice", 150, false).status == ServiceStatus::Forbidden);

    sqlite3_close(db);
    std::filesystem::remove(db_path);
    std::cout << "test_notifications: all tests passed\n";
    return 0;
}
