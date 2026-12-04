#include "data/methods/auth/auth_methods.hpp"
#include "data/methods/sqlite_helpers.hpp"
#include "service/auth_crypto.hpp"
#include "service/mailer.hpp"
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

sqlite3* freshDb(const std::filesystem::path& path) {
    std::filesystem::remove(path);
    sqlite3* db = nullptr;
    assert(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    assert(split::data::detail::configureDatabase(db));
    execSql(db, readFile("data/schema.sql"));
    assert(split::data::ensureAuthSchema(db));
    return db;
}

// Lets a test skip the 60-second resend wait.
void ageLastCode(sqlite3* db, int64_t uid) {
    execSql(db, "UPDATE email_verifications SET last_sent_at = last_sent_at - 120 WHERE user_id = " +
                    std::to_string(uid) + ";");
}

std::string wrongCodeFor(const std::string& code) {
    std::string w = code;
    w[0] = (w[0] == '9') ? '0' : static_cast<char>(w[0] + 1);
    return w;
}

void testCrypto() {
    using namespace split::service::crypto;
    for (int i = 0; i < 200; ++i) {
        auto c = generateNumericCode(6);
        assert(c.size() == 6);
        for (char ch : c) assert(ch >= '0' && ch <= '9');
    }
    assert(sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(constantTimeEquals("123456", "123456"));
    assert(!constantTimeEquals("123456", "123457"));
    assert(!constantTimeEquals("123456", "12345"));
}

void testSignUpAndVerify(sqlite3* db) {
    SplitService svc(db);

    // Email shape checks on sign-up
    for (const char* bad : {"no-at-sign", "a@b", "a@@b.com", "a b@c.com", "a@b.com\r\nBcc: x@y.com", "@b.com", "a@b."}) {
        auto r = svc.registerWithPassword("u" + std::to_string(std::rand()), bad, "longpassword");
        assert(!r.ok() && r.status == ServiceStatus::InvalidInput);
    }

    auto reg = svc.registerWithPassword("miha", "miha@example.com", "longpassword");
    assert(reg.ok());
    const int64_t uid = reg.value->user_id;
    assert(!svc.isEmailVerified(uid));

    // A session exists, but the account is not verified yet.
    assert(svc.authenticateToken(reg.value->token).ok());

    auto first = svc.createEmailVerificationCode(uid);
    assert(first.ok());
    assert(first.value->email == "miha@example.com");
    assert(first.value->code.size() == 6);
    assert(svc.emailCodeResendWait(uid) > 0);

    // Resend too soon
    auto again = svc.createEmailVerificationCode(uid);
    assert(!again.ok() && again.status == ServiceStatus::Conflict);

    // Wrong format
    auto short_code = svc.verifyEmailCode(uid, "123");
    assert(!short_code.ok() && short_code.status == ServiceStatus::InvalidInput);

    // Wrong code counts down tries
    auto wrong = svc.verifyEmailCode(uid, wrongCodeFor(first.value->code));
    assert(!wrong.ok() && wrong.status == ServiceStatus::InvalidInput);
    assert(wrong.error.find("4 tries left") != std::string::npos);

    // A resent code replaces the old one and resets the tries.
    ageLastCode(db, uid);
    auto second = svc.createEmailVerificationCode(uid);
    assert(second.ok());
    if (second.value->code != first.value->code) {
        auto old = svc.verifyEmailCode(uid, first.value->code);
        assert(!old.ok());
    }

    // Spaces and dashes are tolerated
    std::string spaced = second.value->code.substr(0, 3) + " " + second.value->code.substr(3);
    auto ok = svc.verifyEmailCode(uid, spaced);
    assert(ok.ok());
    assert(svc.isEmailVerified(uid));
    assert(!split::data::getEmailCode(db, uid).has_value());  // code is used up

    // Verifying again is harmless; asking for a new code is refused.
    assert(svc.verifyEmailCode(uid, "000000").ok());
    auto after = svc.createEmailVerificationCode(uid);
    assert(!after.ok() && after.status == ServiceStatus::InvalidInput);
}

void testAttemptLimitAndExpiry(sqlite3* db) {
    SplitService svc(db);

    auto reg = svc.registerWithPassword("ana", "ana@example.com", "longpassword");
    assert(reg.ok());
    const int64_t uid = reg.value->user_id;
    auto c = svc.createEmailVerificationCode(uid);
    assert(c.ok());

    for (int i = 0; i < SplitService::kEmailCodeMaxAttempts; ++i) {
        assert(!svc.verifyEmailCode(uid, wrongCodeFor(c.value->code)).ok());
    }
    // Even the right code is refused once the tries are used up.
    auto locked = svc.verifyEmailCode(uid, c.value->code);
    assert(!locked.ok() && locked.status == ServiceStatus::Forbidden);
    assert(!svc.isEmailVerified(uid));

    // Expired code
    ageLastCode(db, uid);
    auto c2 = svc.createEmailVerificationCode(uid);
    assert(c2.ok());
    execSql(db, "UPDATE email_verifications SET expires_at = 1 WHERE user_id = " + std::to_string(uid) + ";");
    auto expired = svc.verifyEmailCode(uid, c2.value->code);
    assert(!expired.ok() && expired.error.find("expired") != std::string::npos);
}

void testMigrationKeepsOldAccountsVerified(const std::filesystem::path& path) {
    std::filesystem::remove(path);
    sqlite3* db = nullptr;
    assert(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    // Users table as it was before email verification.
    execSql(db,
            "CREATE TABLE users (id INTEGER PRIMARY KEY AUTOINCREMENT, username TEXT NOT NULL UNIQUE,"
            " email TEXT NOT NULL UNIQUE, password_hash TEXT NOT NULL DEFAULT '',"
            " photo_url TEXT NOT NULL DEFAULT '', bio TEXT NOT NULL DEFAULT '',"
            " created_at INTEGER NOT NULL DEFAULT 0);"
            "INSERT INTO users (username, email) VALUES ('old', 'old@example.com');");
    assert(split::data::ensureAuthSchema(db));
    assert(split::data::ensureAuthSchema(db));  // safe to run twice
    assert(split::data::isEmailVerified(db, 1) == std::optional<bool>(true));
    sqlite3_close(db);
    std::filesystem::remove(path);
}

void testMailer() {
    using namespace split::service;
    auto e = buildVerificationEmail("a@example.com", "<b>Joy</b>", "012345", 15);
    assert(e.subject.find("012345") != std::string::npos);
    assert(e.text.find("012345") != std::string::npos);
    assert(e.html.find("&lt;b&gt;Joy&lt;/b&gt;") != std::string::npos);  // name is escaped
    assert(e.html.find("<b>Joy</b>") == std::string::npos);

    MailConfig off;  // no SMTP_URL: goes to the log instead
    auto logged = sendMail(off, e);
    assert(logged.ok && logged.logged_only);

    Email injected = e;
    injected.to = "a@example.com\r\nBcc: everyone@example.com";
    assert(!sendMail(off, injected).ok);
}

}  // namespace

int main() {
    const std::filesystem::path db_path = std::filesystem::temp_directory_path() / "split_test_email.db";
    testCrypto();
    {
        sqlite3* db = freshDb(db_path);
        testSignUpAndVerify(db);
        testAttemptLimitAndExpiry(db);
        sqlite3_close(db);
    }
    testMigrationKeepsOldAccountsVerified(db_path);
    testMailer();
    std::filesystem::remove(db_path);
    std::cout << "test_email_verification: all tests passed\n";
    return 0;
}
