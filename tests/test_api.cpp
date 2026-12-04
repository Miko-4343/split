#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string makeTempDbPath() {
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return "/tmp/split_api_test_" + std::to_string(now) + ".db";
}

void cleanupDbFiles(const std::string& db_path) {
    std::error_code ec;
    fs::remove(db_path, ec);
    fs::remove(db_path + "-wal", ec);
    fs::remove(db_path + "-shm", ec);
}

// Without SMTP_URL the server prints verification emails to its log;
// this returns the latest code sent to `email`.
std::string codeFromLog(const std::string& log_path, const std::string& email) {
    std::ifstream f(log_path);
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string log = ss.str();
    const std::regex re("To: " + email + "\\n  Subject: Your Debill verification code: (\\d{6})");
    std::string code;
    for (auto it = std::sregex_iterator(log.begin(), log.end(), re); it != std::sregex_iterator(); ++it) {
        code = (*it)[1].str();
    }
    return code;
}

httplib::Headers bearer(const std::string& token) {
    return {{"Authorization", "Bearer " + token}};
}

json postJson(httplib::Client& cli,
              const std::string& path,
              const json& body,
              const httplib::Headers& headers = {}) {
    auto res = cli.Post(path, headers, body.dump(), "application/json");
    assert(res != nullptr && "HTTP POST failed to connect");
    return json::parse(res->body);
}

int postStatus(httplib::Client& cli,
               const std::string& path,
               const json& body,
               const httplib::Headers& headers = {}) {
    auto res = cli.Post(path, headers, body.dump(), "application/json");
    assert(res != nullptr && "HTTP POST failed to connect");
    return res->status;
}

}  // namespace

int main() {
    const std::string server_bin = "./build/split_server";
    const std::string schema_path = "data/schema.sql";
    const std::string db_path = makeTempDbPath();
    constexpr int kPort = 18080;

    cleanupDbFiles(db_path);
    assert(fs::exists(server_bin) && "Build split_server first");
    assert(fs::exists(schema_path) && "Missing data/schema.sql");

    const std::string cmd = server_bin +
                            " --host 127.0.0.1" +
                            " --port " + std::to_string(kPort) +
                            " --db " + db_path +
                            " --schema " + schema_path +
                            " >/tmp/split_api_test.log 2>&1 &";

    std::thread server_thread([&]() {
        int rc = std::system(cmd.c_str());
        (void)rc;
    });

    httplib::Client cli("127.0.0.1", kPort);
    cli.set_connection_timeout(2, 0);
    cli.set_read_timeout(5, 0);

    // Wait for /health
    bool up = false;
    for (int i = 0; i < 50; ++i) {
        auto r = cli.Get("/health");
        if (r && r->status == 200) {
            up = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    assert(up && "split_server did not become ready in time");

    // 1. Unauthenticated request -> 401
    {
        auto r = cli.Get("/users/1/groups");
        assert(r && r->status == 401);
    }

    // 2. Register two users & test login
    std::string alice_token;
    int64_t alice_id = 0;
    {
        auto r = cli.Post("/auth/register",
                          json{{"username", "alice"},
                               {"email", "alice@example.com"},
                               {"password", "secret123"}}
                              .dump(),
                          "application/json");
        assert(r && r->status == 201);
        auto j = json::parse(r->body);
        alice_id = j["user_id"].get<int64_t>();
        alice_token = j["token"].get<std::string>();
        assert(alice_id > 0 && !alice_token.empty());
    }

    std::string bob_token;
    int64_t bob_id = 0;
    {
        auto r = cli.Post("/auth/register",
                          json{{"username", "bob"},
                               {"email", "bob@example.com"},
                               {"password", "secret123"}}
                              .dump(),
                          "application/json");
        assert(r && r->status == 201);
        auto j = json::parse(r->body);
        bob_id = j["user_id"].get<int64_t>();
        bob_token = j["token"].get<std::string>();
        assert(bob_id > 0 && !bob_token.empty());
    }

    {
        auto r = cli.Post("/auth/login",
                          json{{"login", "alice"}, {"password", "wrongpass"}}.dump(),
                          "application/json");
        assert(r && r->status == 401);
    }

    // 2b. Email verification: the app is locked until the emailed code is entered
    {
        auto r = cli.Get("/users/" + std::to_string(alice_id) + "/groups", bearer(alice_token));
        assert(r && r->status == 403);
        assert(json::parse(r->body).value("code", "") == "email_not_verified");

        auto me = cli.Get("/auth/me", bearer(alice_token));
        assert(me && me->status == 200 && json::parse(me->body)["email_verified"] == false);

        assert(postStatus(cli, "/auth/resend-code", json::object(), bearer(alice_token)) == 429);
        assert(postStatus(cli, "/auth/verify-email", json{{"code", "12"}}, bearer(alice_token)) == 400);

        for (const auto& [email, token] : {std::pair{std::string("alice@example.com"), alice_token},
                                           std::pair{std::string("bob@example.com"), bob_token}}) {
            std::string code;
            for (int i = 0; i < 20 && code.empty(); ++i) {
                code = codeFromLog("/tmp/split_api_test.log", email);
                if (code.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            assert(code.size() == 6 && "verification code not found in server log");
            assert(postStatus(cli, "/auth/verify-email", json{{"code", code}}, bearer(token)) == 200);
        }

        auto ok = cli.Get("/users/" + std::to_string(alice_id) + "/groups", bearer(alice_token));
        assert(ok && ok->status == 200);
    }

    // 3. Cross-user access -> 403
    {
        auto r = cli.Get("/users/" + std::to_string(alice_id) + "/groups", bearer(bob_token));
        assert(r && r->status == 403);
    }

    // 4. Create group as Alice, add Bob, verify member list
    int64_t group_id = 0;
    {
        auto j = postJson(cli, "/groups", json{{"name", "Seoul Trip"}}, bearer(alice_token));
        group_id = j["id"].get<int64_t>();
        assert(group_id > 0);

        int st = postStatus(cli,
                            "/groups/" + std::to_string(group_id) + "/members",
                            json{{"user_id", bob_id}},
                            bearer(alice_token));
        assert(st == 201);

        auto members_res = cli.Get("/groups/" + std::to_string(group_id) + "/members",
                                   bearer(alice_token));
        assert(members_res && members_res->status == 200);
        auto members = json::parse(members_res->body);
        assert(members.is_array() && members.size() == 2);
    }

    // 5. Equal bill: Alice pays 1000 cents split equally between Alice & Bob
    {
        int st = postStatus(cli,
                            "/bills/equal",
                            json{{"group_id", group_id},
                                 {"payer_id", alice_id},
                                 {"total_cents", 1000},
                                 {"participant_user_ids", json::array({alice_id, bob_id})},
                                 {"note", "Lunch"}},
                            bearer(alice_token));
        assert(st == 201);
    }

    // 6. Spoofed payer_id -> 403
    {
        int st = postStatus(cli,
                            "/bills/equal",
                            json{{"group_id", group_id},
                                 {"payer_id", alice_id},
                                 {"total_cents", 500},
                                 {"participant_user_ids", json::array({alice_id, bob_id})}},
                            bearer(bob_token));
        assert(st == 403);
    }

    // 7. Balances & simplify check: Bob owes Alice 500 cents
    {
        auto bal_res = cli.Get("/groups/" + std::to_string(group_id) + "/balances",
                               bearer(alice_token));
        assert(bal_res && bal_res->status == 200);

        auto simp_res = cli.Get("/groups/" + std::to_string(group_id) + "/simplify",
                                bearer(alice_token));
        assert(simp_res && simp_res->status == 200);
        auto plan = json::parse(simp_res->body);
        assert(plan.is_array() && plan.size() == 1);
        assert(plan[0]["from_user_id"].get<int64_t>() == bob_id);
        assert(plan[0]["to_user_id"].get<int64_t>() == alice_id);
        assert(plan[0]["amount_cents"].get<int64_t>() == 500);
    }

    // 8. Settle transfer of 500 cents from Bob to Alice -> plan becomes empty
    {
        int st = postStatus(cli,
                            "/transfers",
                            json{{"group_id", group_id},
                                 {"from_user_id", bob_id},
                                 {"to_user_id", alice_id},
                                 {"amount_cents", 500},
                                 {"note", "Settle lunch"}},
                            bearer(bob_token));
        assert(st == 201);

        auto simp_res = cli.Get("/groups/" + std::to_string(group_id) + "/simplify",
                                bearer(alice_token));
        assert(simp_res && simp_res->status == 200);
        auto plan = json::parse(simp_res->body);
        assert(plan.is_array() && plan.empty());
    }

    // 9. Logout invalidates token -> 401
    {
        auto lo = cli.Post("/auth/logout", bearer(alice_token), "", "application/json");
        assert(lo && lo->status == 200);

        auto after = cli.Get("/users/" + std::to_string(alice_id) + "/groups",
                             bearer(alice_token));
        assert(after && after->status == 401);
    }

    // Stop background server process
    const std::string stop_cmd = "pkill -f '" + server_bin + " --host 127.0.0.1 --port " +
                                   std::to_string(kPort) + "' >/dev/null 2>&1 || true";
    int krc = std::system(stop_cmd.c_str());
    (void)krc;

    if (server_thread.joinable()) {
        server_thread.join();
    }
    cleanupDbFiles(db_path);

    std::cout << "All API integration tests passed!\n";
    return 0;
}   