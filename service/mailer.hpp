#pragma once

#include <string>

namespace split::service {

// SMTP settings, normally read from environment variables:
//   SMTP_URL       smtps://smtp.example.com:465  (TLS from the start), or
//                  smtp://smtp.example.com:587   (upgraded with STARTTLS; required)
//   SMTP_USER      login for the SMTP server
//   SMTP_PASSWORD  password / app password / API key
//   MAIL_FROM      sender address, e.g. noreply@example.com
//   MAIL_FROM_NAME display name (default "Debill")
// With no SMTP_URL, emails are not sent and their text is written to the
// server log instead, which is handy for local testing.
struct MailConfig {
    std::string smtp_url;
    std::string user;
    std::string password;
    std::string from_address;
    std::string from_name = "Debill";
    std::string curl_path = "curl";
    int timeout_seconds = 20;

    bool enabled() const { return !smtp_url.empty(); }
    static MailConfig fromEnv();
};

struct Email {
    std::string to;
    std::string subject;
    std::string text;  // plain-text body
    std::string html;  // optional HTML body
};

struct MailResult {
    bool ok = false;
    bool logged_only = false;  // SMTP not configured; the email went to the log
    std::string error;
};

// Sends an email through the curl CLI (no shell; the password goes in a
// private temp config file, never on the command line).
MailResult sendMail(const MailConfig& config, const Email& email);

// The verification email with the 6-digit code.
Email buildVerificationEmail(const std::string& to, const std::string& username,
                             const std::string& code, int valid_minutes);

}  // namespace split::service
