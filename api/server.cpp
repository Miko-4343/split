#include "server.hpp"

#include "data/methods/auth/auth_methods.hpp"
#include "data/methods/sqlite_helpers.hpp"
#include "service/mailer.hpp"
#include "service/receipt_scanner.hpp"
#include "service/split_service.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace split::api {
namespace {

using json = nlohmann::json;
using split::service::AuthSession;
using split::service::ServiceResult;
using split::service::ServiceStatus;
using split::service::SplitService;

int toHttpStatus(ServiceStatus status, int ok_code = 200) {
    switch (status) {
        case ServiceStatus::Unauthorized:
            return 401;
        case ServiceStatus::Forbidden:
            return 403;
        case ServiceStatus::Ok:
            return ok_code;
        case ServiceStatus::InvalidInput:
            return 400;
        case ServiceStatus::NotFound:
            return 404;
        case ServiceStatus::Conflict:
            return 409;
        case ServiceStatus::DatabaseError:
        default:
            return 500;
    }
}

void setCorsHeaders(httplib::Response& res) {
    res.set_header("Access-Control-Allow-Origin", "*");
    res.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
    res.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization");
}

template <typename T>
void sendServiceResult(httplib::Response& res,
                       const ServiceResult<T>& result,
                       json (*to_json)(const T&),
                       int ok_code = 200) {
    setCorsHeaders(res);
    if (!result.ok()) {
        res.status = toHttpStatus(result.status, ok_code);
        json err_body = {
            {"error", result.error},
            {"status", static_cast<int>(result.status)}
        };
        res.set_content(err_body.dump(), "application/json");
        return;
    }

    res.status = ok_code;
    res.set_content(to_json(*result.value).dump(), "application/json");
}

std::optional<int64_t> parseIdParam(const std::string& s) {
    try {
        size_t idx = 0;
        long long val = std::stoll(s, &idx, 10);
        if (idx != s.size() || val <= 0) {
            return std::nullopt;
        }
        return static_cast<int64_t>(val);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<int64_t> parseOptionalGroupId(const json& body) {
    if (!body.contains("group_id") || body["group_id"].is_null()) {
        return std::nullopt;
    }
    if (!body["group_id"].is_number_integer()) {
        return std::nullopt;
    }
    return body["group_id"].get<int64_t>();
}

void sendBadJson(httplib::Response& res, const std::string& msg) {
    setCorsHeaders(res);
    res.status = 400;
    res.set_content(json{{"error", msg}}.dump(), "application/json");
}

// Checks magic bytes so non-images get a clear 400 instead of an OCR failure.
bool looksLikeImage(const std::string& b) {
    auto starts = [&](std::string_view sig) {
        return b.size() >= sig.size() && std::string_view(b).substr(0, sig.size()) == sig;
    };
    return starts("\x89PNG") || starts("\xFF\xD8\xFF") ||                      // PNG, JPEG
           (starts("RIFF") && b.size() >= 12 && b.compare(8, 4, "WEBP") == 0) ||  // WebP
           starts(std::string_view("II*\0", 4)) || starts(std::string_view("MM\0*", 4)) ||           // TIFF
           starts("BM") || starts("GIF8");                                       // BMP, GIF
}

std::string readFileText(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) {
        return {};
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

const char* splitModeName(split::data::SplitMode mode) {
    switch (mode) {
        case split::data::SplitMode::Equal:
            return "equal";
        case split::data::SplitMode::Percent:
            return "percent";
        case split::data::SplitMode::Claim:
            return "claim";
        default:
            return "unknown";
    }
}

json userToJson(const split::data::User& u) {
    return json{
        {"id", u.id},
        {"username", u.username},
        {"email", u.email},
        {"photo_url", u.photo_url},
        {"bio", u.bio}
    };
}

json groupToJson(const split::data::Group& g) {
    return json{
        {"id", g.id},
        {"name", g.name},
        {"created_at", g.created_at}
    };
}

json billToJson(const split::data::Bill& b) {
    return json{
        {"id", b.id},
        {"group_id", b.group_id.has_value() ? json(*b.group_id) : json(nullptr)},
        {"payer_id", b.payer_id},
        {"total_cents", b.total_cents},
        {"split_mode", splitModeName(b.split_mode)},
        {"note", b.note}
    };
}

json billDetailsToJson(const SplitService::BillDetails& d) {
    json shares_arr = json::array();
    for (const auto& s : d.shares) {
        shares_arr.push_back({{"user_id", s.user_id}, {"bps", s.bps}});
    }

    json items_arr = json::array();
    for (const auto& it : d.items) {
        items_arr.push_back({
            {"id", it.id},
            {"bill_id", it.bill_id},
            {"name", it.name},
            {"price_cents", it.price_cents},
            {"claimant_user_ids", it.claimant_user_ids}
        });
    }

    json charges_arr = json::array();
    for (const auto& c : d.charges) {
        charges_arr.push_back({
            {"id", c.id},
            {"bill_id", c.bill_id},
            {"group_id", c.group_id.has_value() ? json(*c.group_id) : json(nullptr)},
            {"lender_id", c.lender_id},
            {"borrower_id", c.borrower_id},
            {"amount_cents", c.amount_cents},
            {"note", c.note}
        });
    }

    return json{
        {"bill", billToJson(d.bill)},
        {"shares", shares_arr},
        {"items", items_arr},
        {"charges", charges_arr}
    };
}

json transferToJson(const split::data::Transfer& t) {
    return json{
        {"id", t.id},
        {"group_id", t.group_id.has_value() ? json(*t.group_id) : json(nullptr)},
        {"from_user_id", t.from_user_id},
        {"to_user_id", t.to_user_id},
        {"amount_cents", t.amount_cents},
        {"note", t.note}
    };
}

json pairBalanceToJson(const split::data::PairBalance& p) {
    return json{
        {"user_id", p.user_id},
        {"other_user_id", p.other_user_id},
        {"net_cents", p.net_cents}
    };
}

json memberBalancesToJson(const std::vector<split::data::MemberBalance>& vec) {
    json arr = json::array();
    for (const auto& m : vec) {
        arr.push_back({{"user_id", m.user_id}, {"net_cents", m.net_cents}});
    }
    return arr;
}

json suggestedTransfersToJson(const std::vector<split::service::SuggestedTransfer>& plan) {
    json arr = json::array();
    for (const auto& s : plan) {
        arr.push_back({
            {"from_user_id", s.from_user_id},
            {"to_user_id", s.to_user_id},
            {"amount_cents", s.amount_cents}
        });
    }
    return arr;
}

json friendsToJson(const std::vector<SplitService::FriendBalance>& friends) {
    json arr = json::array();
    for (const auto& f : friends) {
        arr.push_back({
            {"user_id", f.user_id},
            {"username", f.username},
            {"photo_url", f.photo_url},
            {"net_cents", f.net_cents}
        });
    }
    return arr;
}

}  // namespace

int runServer(const ServerConfig& config) {
    sqlite3* db = nullptr;
    if (sqlite3_open(config.db_path.c_str(), &db) != SQLITE_OK) {
        std::cerr << "Failed to open SQLite DB at " << config.db_path << "\n";
        if (db) {
            sqlite3_close(db);
        }
        return 1;
    }

    if (!split::data::detail::configureDatabase(db)) {
        std::cerr << "Failed to configure SQLite pragmas\n";
        sqlite3_close(db);
        return 1;
    }

    std::string schema_sql = readFileText(config.schema_path);
    if (!schema_sql.empty()) {
        char* err = nullptr;
        if (sqlite3_exec(db, schema_sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
            std::cerr << "Schema error: " << (err ? err : "unknown") << "\n";
            sqlite3_free(err);
            sqlite3_close(db);
            return 1;
        }
    }

    if (!split::data::ensureAuthSchema(db)) {
        std::cerr << "Failed to prepare the email verification tables\n";
        sqlite3_close(db);
        return 1;
    }

    const split::service::MailConfig mail_config = split::service::MailConfig::fromEnv();
    std::cerr << (mail_config.enabled()
                      ? "Email: sending through " + mail_config.smtp_url + "\n"
                      : std::string("Email: SMTP_URL not set; verification codes are printed to this log\n"));

    SplitService service(db);
    std::mutex svc_mutex;
    httplib::Server svr;

    auto extractBearerToken = [](const httplib::Request& req) -> std::string {
        if (!req.has_header("Authorization")) {
            return {};
        }
        const std::string auth = req.get_header_value("Authorization");
        constexpr std::string_view prefix = "Bearer ";
        if (auth.rfind(prefix, 0) != 0) {
            return {};
        }
        return auth.substr(prefix.size());
    };

    // Any valid session, verified or not. Only for the verification endpoints,
    // /auth/me and logout. Caller must hold svc_mutex.
    auto requireSession = [&](const httplib::Request& req,
                              httplib::Response& res) -> std::optional<int64_t> {
        auto auth_res = service.authenticateToken(extractBearerToken(req));
        if (!auth_res.ok()) {
            setCorsHeaders(res);
            res.status = toHttpStatus(auth_res.status);
            res.set_content(json{{"error", auth_res.error}}.dump(), "application/json");
            return std::nullopt;
        }
        return *auth_res.value;
    };

    // A valid session whose email is verified; everything else in the API uses
    // this. Caller must hold svc_mutex before calling requireAuth.
    auto requireAuth = [&](const httplib::Request& req,
                           httplib::Response& res) -> std::optional<int64_t> {
        auto uid = requireSession(req, res);
        if (!uid) {
            return std::nullopt;
        }
        if (!service.isEmailVerified(*uid)) {
            setCorsHeaders(res);
            res.status = 403;
            res.set_content(json{{"error", "Verify your email to continue"},
                                 {"code", "email_not_verified"}}
                                .dump(),
                            "application/json");
            return std::nullopt;
        }
        return uid;
    };

    // Emails a verification code. Must be called WITHOUT holding svc_mutex
    // (talking to the mail server can take a few seconds).
    auto sendVerificationEmail = [&](const SplitService::EmailCode& c) -> split::service::MailResult {
        return split::service::sendMail(
            mail_config,
            split::service::buildVerificationEmail(c.email, c.username, c.code,
                                                   SplitService::kEmailCodeTtlSeconds / 60));
    };

    // Account info for the sign-in responses and /auth/me. Caller holds svc_mutex.
    auto accountJson = [&](int64_t uid) {
        json j = {{"user_id", uid},
                  {"email_verified", service.isEmailVerified(uid)},
                  {"resend_in", service.emailCodeResendWait(uid)}};
        auto u = service.getUser(uid);
        if (u.ok()) {
            j["username"] = u.value->username;
            j["email"] = u.value->email;
        }
        return j;
    };

    auto sendForbidden = [](httplib::Response& res, const std::string& msg) {
        setCorsHeaders(res);
        res.status = 403;
        res.set_content(json{{"error", msg}}.dump(), "application/json");
    };

    auto requireGroupMember = [&](httplib::Response& res,
                                int64_t group_id,
                                int64_t user_id) -> bool {
        if (!service.isMemberOfGroup(group_id, user_id)) {
            sendForbidden(res, "Not a member of this group");
            return false;
        }
        return true;
    };

    // CORS preflight
    svr.Options(R"(.*)", [](const httplib::Request&, httplib::Response& res) {
        setCorsHeaders(res);
        res.status = 204;
    });

    // Health check
    svr.Get("/health", [](const httplib::Request&, httplib::Response& res) {
        setCorsHeaders(res);
        res.set_content(json{{"status", "ok"}}.dump(), "application/json");
    });

    svr.Get("/", [](const httplib::Request&, httplib::Response& res) {
        std::string html = readFileText("web/index.html");
        if (html.empty()) {
            res.status = 404;
            res.set_content("web/index.html not found", "text/plain");
            return;
        }
        res.set_content(html, "text/html; charset=utf-8");
    });

    // Auth
    svr.Post("/auth/register", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }

        json out;
        std::optional<SplitService::EmailCode> code;
        {
            std::lock_guard<std::mutex> lock(svc_mutex);
            auto r = service.registerWithPassword(
                body.value("username", ""),
                body.value("email", ""),
                body.value("password", ""),
                body.value("photo_url", ""),
                body.value("bio", ""));
            if (!r.ok()) {
                sendServiceResult<AuthSession>(
                    res, r, [](const AuthSession&) { return json{}; }, 201);
                return;
            }
            out = accountJson(r.value->user_id);
            out["token"] = r.value->token;
            auto c = service.createEmailVerificationCode(r.value->user_id);
            if (c.ok()) {
                code = *c.value;
                out["resend_in"] = SplitService::kEmailCodeResendSeconds;
            }
        }
        if (code) {
            auto sent = sendVerificationEmail(*code);
            out["email_sent"] = sent.ok;
            if (!sent.ok) out["email_error"] = sent.error;
        }
        setCorsHeaders(res);
        res.status = 201;
        res.set_content(out.dump(), "application/json");
    });

    svr.Post("/auth/login", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }

        json out;
        std::optional<SplitService::EmailCode> code;
        {
            std::lock_guard<std::mutex> lock(svc_mutex);
            auto r = service.loginWithPassword(body.value("login", ""), body.value("password", ""));
            if (!r.ok()) {
                sendServiceResult<AuthSession>(
                    res, r, [](const AuthSession&) { return json{}; }, 200);
                return;
            }
            if (!service.isEmailVerified(r.value->user_id)) {
                // Fails quietly within the resend cooldown; the earlier code still works.
                auto c = service.createEmailVerificationCode(r.value->user_id);
                if (c.ok()) code = *c.value;
            }
            out = accountJson(r.value->user_id);
            out["token"] = r.value->token;
        }
        if (code) {
            auto sent = sendVerificationEmail(*code);
            out["email_sent"] = sent.ok;
            if (!sent.ok) out["email_error"] = sent.error;
        }
        setCorsHeaders(res);
        res.status = 200;
        res.set_content(out.dump(), "application/json");
    });

    // Who am I, and is my email verified? Works before verification.
    svr.Get("/auth/me", [&](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireSession(req, res);
        if (!uid) {
            return;
        }
        setCorsHeaders(res);
        res.set_content(accountJson(*uid).dump(), "application/json");
    });

    svr.Post("/auth/verify-email", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        std::string code;
        if (body.contains("code") && body["code"].is_string()) {
            code = body["code"].get<std::string>();
        } else if (body.contains("code") && body["code"].is_number_integer()) {
            code = std::to_string(body["code"].get<int64_t>());
            code.insert(0, code.size() < 6 ? 6 - code.size() : 0, '0');  // leading zeros
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireSession(req, res);
        if (!uid) {
            return;
        }
        auto r = service.verifyEmailCode(*uid, code);
        sendServiceResult<bool>(res, r, [](const bool& ok) { return json{{"verified", ok}}; });
    });

    svr.Post("/auth/resend-code", [&](const httplib::Request& req, httplib::Response& res) {
        std::optional<SplitService::EmailCode> code;
        {
            std::lock_guard<std::mutex> lock(svc_mutex);
            auto uid = requireSession(req, res);
            if (!uid) {
                return;
            }
            auto c = service.createEmailVerificationCode(*uid);
            if (!c.ok()) {
                setCorsHeaders(res);
                res.status = c.status == split::service::ServiceStatus::Conflict ? 429
                                                                                 : toHttpStatus(c.status);
                res.set_content(json{{"error", c.error},
                                     {"resend_in", service.emailCodeResendWait(*uid)}}
                                    .dump(),
                                "application/json");
                return;
            }
            code = *c.value;
        }
        auto sent = sendVerificationEmail(*code);
        setCorsHeaders(res);
        if (!sent.ok) {
            res.status = 502;
            res.set_content(json{{"error", "Couldn't send the email: " + sent.error},
                                 {"resend_in", SplitService::kEmailCodeResendSeconds}}
                                .dump(),
                            "application/json");
            return;
        }
        res.set_content(json{{"sent", true}, {"resend_in", SplitService::kEmailCodeResendSeconds}}.dump(),
                        "application/json");
    });

    svr.Post("/auth/logout", [&](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireSession(req, res);
        if (!uid) {
            return;
        }
        service.logoutToken(extractBearerToken(req));
        setCorsHeaders(res);
        res.status = 200;
        res.set_content(json{{"logged_out", true}}.dump(), "application/json");
    });

    // Users
    svr.Get(R"(/users/(\d+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto id = parseIdParam(req.matches[1]);
        if (!id) {
            sendBadJson(res, "Invalid user id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        sendServiceResult(res, service.getUser(*id), userToJson);
    });

    svr.Get("/users/lookup", [&](const httplib::Request& req, httplib::Response& res) {
        if (!req.has_param("username")) {
            sendBadJson(res, "username query param is required");
            return;
        }
        const std::string username = req.get_param_value("username");
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        sendServiceResult(res, service.getUserByUsername(username), userToJson);
    });

    svr.Get(R"(/users/(\d+)/groups)", [&](const httplib::Request& req, httplib::Response& res) {
        auto target_id = parseIdParam(req.matches[1]);
        if (!target_id) {
            sendBadJson(res, "Invalid user id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (*uid != *target_id) {
            sendForbidden(res, "Access denied");
            return;
        }
        auto r = service.getUserGroups(*target_id);
        sendServiceResult<std::vector<split::data::Group>>(
            res, r, [](const std::vector<split::data::Group>& groups) {
                json arr = json::array();
                for (const auto& g : groups) {
                    arr.push_back(groupToJson(g));
                }
                return arr;
            });
    });

    svr.Get(R"(/users/(\d+)/bills)", [&](const httplib::Request& req, httplib::Response& res) {
        auto target_id = parseIdParam(req.matches[1]);
        if (!target_id) {
            sendBadJson(res, "Invalid user id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (*uid != *target_id) {
            sendForbidden(res, "Access denied");
            return;
        }
        auto r = service.getDirectBills(*target_id);
        sendServiceResult<std::vector<split::data::Bill>>(
            res, r, [](const std::vector<split::data::Bill>& bills) {
                json arr = json::array();
                for (const auto& b : bills) {
                    arr.push_back(billToJson(b));
                }
                return arr;
            });
    });

    svr.Get(R"(/users/(\d+)/transfers)", [&](const httplib::Request& req, httplib::Response& res) {
        auto target_id = parseIdParam(req.matches[1]);
        if (!target_id) {
            sendBadJson(res, "Invalid user id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (*uid != *target_id) {
            sendForbidden(res, "Access denied");
            return;
        }
        auto r = service.getDirectTransfers(*target_id);
        sendServiceResult<std::vector<split::data::Transfer>>(
            res, r, [](const std::vector<split::data::Transfer>& transfers) {
                json arr = json::array();
                for (const auto& t : transfers) {
                    arr.push_back(transferToJson(t));
                }
                return arr;
            });
    });

    // Friends
    svr.Get("/friends", [&](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        sendServiceResult(res, service.getUserFriends(*uid), friendsToJson);
    });

    svr.Post("/friends", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        if (!body.contains("friend_user_id") || !body["friend_user_id"].is_number_integer()) {
            sendBadJson(res, "friend_user_id is required");
            return;
        }
        const int64_t friend_id = body["friend_user_id"].get<int64_t>();

        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        auto r = service.addFriend(*uid, friend_id);
        sendServiceResult<bool>(
            res, r, [](const bool& ok) { return json{{"added", ok}}; }, 201);
    });

    svr.Delete(R"(/friends/(\d+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto friend_id = parseIdParam(req.matches[1]);
        if (!friend_id) {
            sendBadJson(res, "Invalid friend user id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        auto r = service.removeFriend(*uid, *friend_id);
        sendServiceResult<bool>(
            res, r, [](const bool& ok) { return json{{"removed", ok}}; });
    });

    // Groups
    svr.Post("/groups", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        const std::string name = body.value("name", "");

        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        auto r = service.createGroupWithCreator(name, *uid);
        sendServiceResult<int64_t>(
            res, r, [](const int64_t& id) { return json{{"id", id}}; }, 201);
    });

    svr.Get(R"(/groups/(\d+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto id = parseIdParam(req.matches[1]);
        if (!id) {
            sendBadJson(res, "Invalid group id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (!requireGroupMember(res, *id, *uid)) {
            return;
        }
        sendServiceResult(res, service.getGroup(*id), groupToJson);
    });

    svr.Get(R"(/groups/(\d+)/members)", [&](const httplib::Request& req, httplib::Response& res) {
        auto id = parseIdParam(req.matches[1]);
        if (!id) {
            sendBadJson(res, "Invalid group id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (!requireGroupMember(res, *id, *uid)) {
            return;
        }
        auto r = service.getGroupMembers(*id);
        sendServiceResult<std::vector<split::data::User>>(
            res, r, [](const std::vector<split::data::User>& users) {
                json arr = json::array();
                for (const auto& u : users) {
                    arr.push_back(userToJson(u));
                }
                return arr;
            });
    });

    svr.Post(R"(/groups/(\d+)/members)", [&](const httplib::Request& req, httplib::Response& res) {
        auto gid = parseIdParam(req.matches[1]);
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        if (!gid || !body.contains("user_id") || !body["user_id"].is_number_integer()) {
            sendBadJson(res, "Invalid group_id or user_id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (!requireGroupMember(res, *gid, *uid)) {
            return;
        }
        auto r = service.addMemberToGroup(*gid, body["user_id"].get<int64_t>());
        sendServiceResult<bool>(
            res, r, [](const bool& ok) { return json{{"added", ok}}; }, 201);
    });

    svr.Delete(R"(/groups/(\d+)/members/(\d+))",
               [&](const httplib::Request& req, httplib::Response& res) {
                   auto gid = parseIdParam(req.matches[1]);
                   auto member_id = parseIdParam(req.matches[2]);
                   if (!gid || !member_id) {
                       sendBadJson(res, "Invalid group_id or user_id");
                       return;
                   }
                   std::lock_guard<std::mutex> lock(svc_mutex);
                   auto uid = requireAuth(req, res);
                   if (!uid) {
                       return;
                   }
                   if (!requireGroupMember(res, *gid, *uid)) {
                       return;
                   }
                   auto r = service.removeMemberSafely(*gid, *member_id);
                   sendServiceResult<bool>(res, r,
                                         [](const bool& ok) { return json{{"removed", ok}}; });
               });

    // Bills: Equal
    // Scan a receipt photo into line items. Nothing is saved: the client uses the
    // result to pre-fill the claim-bill form so the user can review it first.
    // Accepts multipart/form-data with an "image" file, or a raw image/* body.
    svr.Post("/bills/scan", [&](const httplib::Request& req, httplib::Response& res) {
        {
            std::lock_guard<std::mutex> lock(svc_mutex);
            if (!requireAuth(req, res)) {
                return;
            }
        }
        // OCR is slow, so it runs without holding svc_mutex.

        std::string image;
        if (req.is_multipart_form_data()) {
            if (!req.has_file("image")) {
                sendBadJson(res, "Missing 'image' file field");
                return;
            }
            image = req.get_file_value("image").content;
        } else {
            image = req.body;
        }

        constexpr size_t kMaxImageBytes = 10 * 1024 * 1024;
        if (image.empty()) {
            sendBadJson(res, "Empty image");
            return;
        }
        if (image.size() > kMaxImageBytes) {
            setCorsHeaders(res);
            res.status = 413;
            res.set_content(json{{"error", "Image is larger than 10 MB"}}.dump(), "application/json");
            return;
        }
        if (!looksLikeImage(image)) {
            sendBadJson(res, "Unsupported file: upload a PNG, JPEG, WebP, TIFF, BMP or GIF image");
            return;
        }

        split::service::OcrConfig ocr_cfg;
        ocr_cfg.tesseract_path = config.tesseract_path;
        ocr_cfg.language = config.ocr_lang;
        auto scan = split::service::scanReceiptImage(image, ocr_cfg);
        if (!scan.ok) {
            setCorsHeaders(res);
            res.status = 502;
            res.set_content(json{{"error", scan.error}}.dump(), "application/json");
            return;
        }
        const auto& scanned = scan.receipt;
        json items = json::array();
        for (const auto& it : scanned.items) {
            items.push_back({{"name", it.name}, {"price_cents", it.price_cents}});
        }
        json discounts = json::array();
        for (const auto& d : scanned.discounts) {
            discounts.push_back({
                {"name", d.name},
                {"amount_cents", d.amount_cents},
                {"applies_to", d.applies_to.has_value() ? json(*d.applies_to) : json(nullptr)},
            });
        }
        setCorsHeaders(res);
        res.status = 200;
        res.set_content(json{
                            {"items", items},
                            {"discounts", discounts},
                            {"items_sum_cents", scanned.items_sum_cents},
                            {"total_cents", scanned.total_cents.has_value()
                                                ? json(*scanned.total_cents)
                                                : json(nullptr)},
                            {"warnings", scanned.warnings},
                            {"raw_text", scanned.raw_text},
                        }
                            .dump(),
                        "application/json");
    });

    svr.Post("/bills/equal", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        if (!body.contains("payer_id") || !body["payer_id"].is_number_integer() ||
            !body.contains("total_cents") || !body["total_cents"].is_number_integer() ||
            !body.contains("participant_user_ids") || !body["participant_user_ids"].is_array()) {
            sendBadJson(res, "Missing or invalid equal bill fields");
            return;
        }
        auto group_id = parseOptionalGroupId(body);
        int64_t payer_id = body["payer_id"].get<int64_t>();
        int64_t total_cents = body["total_cents"].get<int64_t>();
        std::string note = body.value("note", "");

        std::vector<int64_t> participants;
        for (const auto& item : body["participant_user_ids"]) {
            if (!item.is_number_integer()) {
                sendBadJson(res, "participant_user_ids must contain integers");
                return;
            }
            participants.push_back(item.get<int64_t>());
        }

        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (*uid != payer_id) {
            sendForbidden(res, "payer_id must match authenticated user");
            return;
        }
        if (group_id.has_value() && !requireGroupMember(res, *group_id, *uid)) {
            return;
        }
        auto r = service.addEqualBill(group_id, payer_id, total_cents, participants, note);
        sendServiceResult<int64_t>(
            res, r, [](const int64_t& id) { return json{{"id", id}}; }, 201);
    });

    // Bills: Percent
    svr.Post("/bills/percent", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        if (!body.contains("payer_id") || !body["payer_id"].is_number_integer() ||
            !body.contains("total_cents") || !body["total_cents"].is_number_integer() ||
            !body.contains("shares") || !body["shares"].is_array()) {
            sendBadJson(res, "Missing or invalid percent bill fields");
            return;
        }
        auto group_id = parseOptionalGroupId(body);
        int64_t payer_id = body["payer_id"].get<int64_t>();
        int64_t total_cents = body["total_cents"].get<int64_t>();
        std::string note = body.value("note", "");

        std::vector<split::data::BillShareInput> shares;
        for (const auto& s : body["shares"]) {
            const char* bps_key = s.contains("bps") ? "bps" : "share_bps";
            if (!s.contains("user_id") || !s["user_id"].is_number_integer() ||
                !s.contains(bps_key) || !s[bps_key].is_number_integer()) {
                sendBadJson(res, "Each share must have integer user_id and bps");
                return;
            }
            shares.push_back(split::data::BillShareInput{
                s["user_id"].get<int64_t>(),
                s[bps_key].get<int32_t>()});
        }

        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (*uid != payer_id) {
            sendForbidden(res, "payer_id must match authenticated user");
            return;
        }
        if (group_id.has_value() && !requireGroupMember(res, *group_id, *uid)) {
            return;
        }
        auto r = service.addPercentBill(group_id, payer_id, total_cents, shares, note);
        sendServiceResult<int64_t>(
            res, r, [](const int64_t& id) { return json{{"id", id}}; }, 201);
    });

    // Bills: Claim
    svr.Post("/bills/claim", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        if (!body.contains("payer_id") || !body["payer_id"].is_number_integer() ||
            !body.contains("total_cents") || !body["total_cents"].is_number_integer() ||
            !body.contains("items") || !body["items"].is_array()) {
            sendBadJson(res, "Missing or invalid claim bill fields");
            return;
        }
        auto group_id = parseOptionalGroupId(body);
        int64_t payer_id = body["payer_id"].get<int64_t>();
        int64_t total_cents = body["total_cents"].get<int64_t>();
        std::string note = body.value("note", "");

        std::vector<split::data::BillItemInput> items;
        for (const auto& it : body["items"]) {
            if (!it.contains("name") || !it["name"].is_string() ||
                !it.contains("price_cents") || !it["price_cents"].is_number_integer() ||
                !it.contains("claimant_user_ids") || !it["claimant_user_ids"].is_array()) {
                sendBadJson(res, "Each item must have name, price_cents, and claimant_user_ids");
                return;
            }
            split::data::BillItemInput item_in;
            item_in.name = it["name"].get<std::string>();
            item_in.price_cents = it["price_cents"].get<int64_t>();
            for (const auto& uid_val : it["claimant_user_ids"]) {
                if (!uid_val.is_number_integer()) {
                    sendBadJson(res, "claimant_user_ids must contain integers");
                    return;
                }
                item_in.claimant_user_ids.push_back(uid_val.get<int64_t>());
            }
            items.push_back(std::move(item_in));
        }

        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (*uid != payer_id) {
            sendForbidden(res, "payer_id must match authenticated user");
            return;
        }
        if (group_id.has_value() && !requireGroupMember(res, *group_id, *uid)) {
            return;
        }
        auto r = service.addClaimBill(group_id, payer_id, total_cents, items, note);
        sendServiceResult<int64_t>(
            res, r, [](const int64_t& id) { return json{{"id", id}}; }, 201);
    });

    // Update authenticated user's claimed items on a Claim bill
    svr.Post(R"(/bills/(\d+)/claims)", [&](const httplib::Request& req, httplib::Response& res) {
        auto bill_id = parseIdParam(req.matches[1]);
        if (!bill_id) {
            sendBadJson(res, "Invalid bill id");
            return;
        }

        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }

        if (!body.contains("claimed_item_ids") || !body["claimed_item_ids"].is_array()) {
            sendBadJson(res, "claimed_item_ids array is required");
            return;
        }

        std::vector<int64_t> claimed_item_ids;
        for (const auto& entry : body["claimed_item_ids"]) {
            if (!entry.is_number_integer()) {
                sendBadJson(res, "claimed_item_ids must contain integers");
                return;
            }
            claimed_item_ids.push_back(entry.get<int64_t>());
        }

        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }

        auto details_res = service.getBillDetails(*bill_id);
        if (!details_res.ok()) {
            sendServiceResult<bool>(
                res,
                ServiceResult<bool>{details_res.status, details_res.error, std::nullopt},
                [](const bool& ok) { return json{{"updated", ok}}; });
            return;
        }

        const auto& bill = details_res.value->bill;
        if (bill.group_id.has_value()) {
            if (!requireGroupMember(res, *bill.group_id, *uid)) {
                return;
            }
        } else {
            bool allowed = (bill.payer_id == *uid);
            for (const auto& c : details_res.value->charges) {
                if (c.lender_id == *uid || c.borrower_id == *uid) {
                    allowed = true;
                    break;
                }
            }
            if (!allowed) {
                sendForbidden(res, "Access denied");
                return;
            }
        }

        auto r = service.updateBillItemClaims(*bill_id, *uid, claimed_item_ids);
        sendServiceResult<bool>(res, r, [](const bool& ok) { return json{{"updated", ok}}; });
    });

    svr.Get(R"(/bills/(\d+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto id = parseIdParam(req.matches[1]);
        if (!id) {
            sendBadJson(res, "Invalid bill id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        auto details_res = service.getBillDetails(*id);
        if (details_res.ok() && details_res.value->bill.group_id.has_value() &&
            !requireGroupMember(res, *details_res.value->bill.group_id, *uid)) {
            return;
        }
        sendServiceResult(res, details_res, billDetailsToJson);
    });

    svr.Delete(R"(/bills/(\d+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto id = parseIdParam(req.matches[1]);
        if (!id) {
            sendBadJson(res, "Invalid bill id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        auto details_res = service.getBillDetails(*id);
        if (!details_res.ok()) {
            sendServiceResult<bool>(
                res,
                ServiceResult<bool>{details_res.status, details_res.error, std::nullopt},
                [](const bool& ok) { return json{{"deleted", ok}}; });
            return;
        }
        if (details_res.value->bill.payer_id != *uid) {
            sendForbidden(res, "Only the bill payer can delete this bill");
            return;
        }
        auto r = service.removeBill(*id);
        sendServiceResult<bool>(res, r, [](const bool& ok) { return json{{"deleted", ok}}; });
    });

    svr.Get(R"(/groups/(\d+)/bills)", [&](const httplib::Request& req, httplib::Response& res) {
        auto gid = parseIdParam(req.matches[1]);
        if (!gid) {
            sendBadJson(res, "Invalid group id");
            return;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (!requireGroupMember(res, *gid, *uid)) {
            return;
        }
        auto r = service.getGroupBills(*gid);
        sendServiceResult<std::vector<split::data::Bill>>(
            res, r, [](const std::vector<split::data::Bill>& bills) {
                json arr = json::array();
                for (const auto& b : bills) {
                    arr.push_back(billToJson(b));
                }
                return arr;
            });
    });

    // Transfers & Balances
    svr.Post("/transfers", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (...) {
            sendBadJson(res, "Invalid JSON body");
            return;
        }
        if (!body.contains("from_user_id") || !body["from_user_id"].is_number_integer() ||
            !body.contains("to_user_id") || !body["to_user_id"].is_number_integer() ||
            !body.contains("amount_cents") || !body["amount_cents"].is_number_integer()) {
            sendBadJson(res, "Missing or invalid transfer fields");
            return;
        }
        auto group_id = parseOptionalGroupId(body);
        int64_t from_id = body["from_user_id"].get<int64_t>();
        int64_t to_id = body["to_user_id"].get<int64_t>();
        int64_t amount_cents = body["amount_cents"].get<int64_t>();
        std::string note = body.value("note", "");

        std::lock_guard<std::mutex> lock(svc_mutex);
        auto uid = requireAuth(req, res);
        if (!uid) {
            return;
        }
        if (*uid != from_id && *uid != to_id) {
            sendForbidden(res, "Authenticated user must be sender or recipient");
            return;
        }
        if (group_id.has_value() && !requireGroupMember(res, *group_id, *uid)) {
            return;
        }
        auto r = service.settleTransfer(group_id, from_id, to_id, amount_cents, note);
        sendServiceResult<int64_t>(
            res, r, [](const int64_t& id) { return json{{"id", id}}; }, 201);
    });

    svr.Get(R"(/groups/(\d+)/transfers)",
            [&](const httplib::Request& req, httplib::Response& res) {
                auto gid = parseIdParam(req.matches[1]);
                if (!gid) {
                    sendBadJson(res, "Invalid group id");
                    return;
                }
                std::lock_guard<std::mutex> lock(svc_mutex);
                auto uid = requireAuth(req, res);
                if (!uid) {
                    return;
                }
                if (!requireGroupMember(res, *gid, *uid)) {
                    return;
                }
                auto r = service.getGroupTransfers(*gid);
                sendServiceResult<std::vector<split::data::Transfer>>(
                    res, r, [](const std::vector<split::data::Transfer>& transfers) {
                        json arr = json::array();
                        for (const auto& t : transfers) {
                            arr.push_back(transferToJson(t));
                        }
                        return arr;
                    });
            });

    svr.Get(R"(/groups/(\d+)/balances)",
            [&](const httplib::Request& req, httplib::Response& res) {
                auto gid = parseIdParam(req.matches[1]);
                if (!gid) {
                    sendBadJson(res, "Invalid group id");
                    return;
                }
                std::lock_guard<std::mutex> lock(svc_mutex);
                auto uid = requireAuth(req, res);
                if (!uid) {
                    return;
                }
                if (!requireGroupMember(res, *gid, *uid)) {
                    return;
                }
                sendServiceResult(res, service.getGroupMemberBalances(*gid), memberBalancesToJson);
            });

    svr.Get(R"(/groups/(\d+)/simplify)",
            [&](const httplib::Request& req, httplib::Response& res) {
                auto gid = parseIdParam(req.matches[1]);
                if (!gid) {
                    sendBadJson(res, "Invalid group id");
                    return;
                }
                std::lock_guard<std::mutex> lock(svc_mutex);
                auto uid = requireAuth(req, res);
                if (!uid) {
                    return;
                }
                if (!requireGroupMember(res, *gid, *uid)) {
                    return;
                }
                sendServiceResult(res, service.simplifyGroupDebts(*gid), suggestedTransfersToJson);
            });

    svr.Get("/balances/pair", [&](const httplib::Request& req, httplib::Response& res) {
        if (!req.has_param("user_id") || !req.has_param("other_user_id")) {
            sendBadJson(res, "user_id and other_user_id query params are required");
            return;
        }
        auto target_uid = parseIdParam(req.get_param_value("user_id"));
        auto other_id = parseIdParam(req.get_param_value("other_user_id"));
        if (!target_uid || !other_id) {
            sendBadJson(res, "Invalid user_id or other_user_id");
            return;
        }
        std::optional<int64_t> group_id;
        if (req.has_param("group_id")) {
            auto gid = parseIdParam(req.get_param_value("group_id"));
            if (!gid) {
                sendBadJson(res, "Invalid group_id");
                return;
            }
            group_id = *gid;
        }
        std::lock_guard<std::mutex> lock(svc_mutex);
        auto auth_uid = requireAuth(req, res);
        if (!auth_uid) {
            return;
        }
        if (*auth_uid != *target_uid && *auth_uid != *other_id) {
            sendForbidden(res, "Access denied");
            return;
        }
        if (group_id.has_value() && !requireGroupMember(res, *group_id, *auth_uid)) {
            return;
        }
        sendServiceResult(res, service.getPairwiseBalance(group_id, *target_uid, *other_id),
                          pairBalanceToJson);
    });

    std::cout << "Starting Split HTTP server on " << config.host << ":" << config.port
              << " using DB " << config.db_path << "\n";
    if (!svr.listen(config.host.c_str(), config.port)) {
        std::cerr << "Failed to bind server on " << config.host << ":" << config.port << "\n";
        sqlite3_close(db);
        return 1;
    }

    sqlite3_close(db);
    return 0;
}

}  // namespace split::api