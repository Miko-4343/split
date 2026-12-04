#include "mailer.hpp"
#include "subprocess.hpp"

#include <cstdlib>
#include <ctime>
#include <iostream>
#include <random>
#include <sstream>

namespace split::service {
namespace {

std::string envOr(const char* name, const std::string& fallback = "") {
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : fallback;
}

bool hasLineBreak(const std::string& s) {
    return s.find_first_of("\r\n") != std::string::npos;
}

// Quotes a value for a curl config file ("..." with \ and " escaped).
std::string curlQuote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out + "\"";
}

// Normalises line endings to CRLF, as email requires.
std::string crlf(const std::string& s) {
    std::string out;
    out.reserve(s.size() + s.size() / 20);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') continue;
        if (s[i] == '\n') out += "\r\n";
        else out += s[i];
    }
    return out;
}

// Quoted-printable (RFC 2045): 7-bit safe and wrapped at 76 characters, so no
// line ever exceeds SMTP's 998-character limit, whatever the body contains.
std::string quotedPrintable(const std::string& text) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    size_t line_len = 0;
    auto emit = [&](const std::string& piece) {
        if (line_len + piece.size() > 75) {  // leave room for the soft break "="
            out += "=\r\n";
            line_len = 0;
        }
        out += piece;
        line_len += piece.size();
    };
    const std::string body = crlf(text);
    for (size_t i = 0; i < body.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(body[i]);
        if (c == '\r' && i + 1 < body.size() && body[i + 1] == '\n') {
            // Trailing spaces before a line break must be encoded.
            if (!out.empty() && (out.back() == ' ' || out.back() == '\t')) {
                char last = out.back();
                out.pop_back();
                --line_len;
                emit(std::string("=") + hex[last >> 4] + hex[last & 15]);
            }
            out += "\r\n";
            line_len = 0;
            ++i;
        } else if ((c >= 33 && c <= 126 && c != '=') || c == ' ' || c == '\t') {
            emit(std::string(1, static_cast<char>(c)));
        } else {
            emit(std::string("=") + hex[c >> 4] + hex[c & 15]);
        }
    }
    return out;
}

std::string rfc2822Date() {
    char buf[64];
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&now, &tm);
    std::strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M:%S +0000", &tm);
    return buf;
}

std::string randomToken() {
    std::random_device rd;
    std::ostringstream out;
    out << std::hex << rd() << rd() << rd();
    return out.str();
}

std::string domainOf(const std::string& address) {
    auto at = address.find('@');
    return at == std::string::npos ? "localhost" : address.substr(at + 1);
}

std::string buildMessage(const MailConfig& cfg, const Email& email) {
    const std::string boundary = "=_debill_" + randomToken();
    std::ostringstream m;
    m << "From: " << cfg.from_name << " <" << cfg.from_address << ">\r\n"
      << "To: <" << email.to << ">\r\n"
      << "Subject: " << email.subject << "\r\n"
      << "Date: " << rfc2822Date() << "\r\n"
      << "Message-ID: <" << randomToken() << "@" << domainOf(cfg.from_address) << ">\r\n"
      << "MIME-Version: 1.0\r\n";
    if (email.html.empty()) {
        m << "Content-Type: text/plain; charset=UTF-8\r\n"
          << "Content-Transfer-Encoding: quoted-printable\r\n\r\n"
          << quotedPrintable(email.text) << "\r\n";
    } else {
        m << "Content-Type: multipart/alternative; boundary=\"" << boundary << "\"\r\n\r\n"
          << "--" << boundary << "\r\n"
          << "Content-Type: text/plain; charset=UTF-8\r\n"
          << "Content-Transfer-Encoding: quoted-printable\r\n\r\n"
          << quotedPrintable(email.text) << "\r\n"
          << "--" << boundary << "\r\n"
          << "Content-Type: text/html; charset=UTF-8\r\n"
          << "Content-Transfer-Encoding: quoted-printable\r\n\r\n"
          << quotedPrintable(email.html) << "\r\n"
          << "--" << boundary << "--\r\n";
    }
    return m.str();
}

}  // namespace

MailConfig MailConfig::fromEnv() {
    MailConfig c;
    c.smtp_url = envOr("SMTP_URL");
    c.user = envOr("SMTP_USER");
    c.password = envOr("SMTP_PASSWORD");
    c.from_address = envOr("MAIL_FROM", c.user);
    c.from_name = envOr("MAIL_FROM_NAME", "Debill");
    return c;
}

MailResult sendMail(const MailConfig& cfg, const Email& email) {
    MailResult result;
    // Header injection guard: nothing that ends up in a header may contain a line break.
    if (hasLineBreak(email.to) || hasLineBreak(email.subject) ||
        hasLineBreak(cfg.from_address) || hasLineBreak(cfg.from_name) || email.to.empty()) {
        result.error = "Invalid email address or subject";
        return result;
    }

    if (!cfg.enabled()) {
        std::cerr << "[mail] SMTP_URL is not set, so this email was not sent:\n"
                  << "  To: " << email.to << "\n  Subject: " << email.subject << "\n"
                  << email.text << "\n" << std::flush;
        result.ok = true;
        result.logged_only = true;
        return result;
    }
    if (cfg.from_address.empty()) {
        result.error = "MAIL_FROM is not set";
        return result;
    }

    TempFile message;
    TempFile config;
    if (!message.ok || !config.ok || !writeAll(message.path, buildMessage(cfg, email))) {
        result.error = "Could not prepare the email";
        return result;
    }

    std::ostringstream c;
    c << "url = " << curlQuote(cfg.smtp_url) << "\n"
      << "mail-from = " << curlQuote(cfg.from_address) << "\n"
      << "mail-rcpt = " << curlQuote(email.to) << "\n"
      << "upload-file = " << curlQuote(message.path) << "\n"
      << "max-time = " << cfg.timeout_seconds << "\n"
      << "ssl-reqd\n"     // never send over an unencrypted connection
      << "silent\n"
      << "show-error\n";
    if (!cfg.user.empty()) {
        c << "user = " << curlQuote(cfg.user + ":" + cfg.password) << "\n";
    }
    if (!writeAll(config.path, c.str())) {
        result.error = "Could not prepare the email";
        return result;
    }

    auto r = runProcess({cfg.curl_path, "--config", config.path}, cfg.timeout_seconds + 5,
                        /*merge_stderr=*/true);
    if (!r.started) {
        result.error = "curl is not installed on the server";
    } else if (r.timed_out) {
        result.error = "The mail server did not respond in time";
    } else if (r.exit_code != 0) {
        result.error = "The mail server refused the email";
        std::cerr << "[mail] sending to " << email.to << " failed (curl exit " << r.exit_code
                  << "): " << r.out << std::flush;
    } else {
        result.ok = true;
    }
    return result;
}

Email buildVerificationEmail(const std::string& to, const std::string& username,
                             const std::string& code, int valid_minutes) {
    Email e;
    e.to = to;
    e.subject = "Your Debill verification code: " + code;
    const std::string mins = std::to_string(valid_minutes);
    e.text =
        "Hi " + username + ",\n\n"
        "Your Debill verification code is:\n\n"
        "    " + code + "\n\n"
        "Enter it in the app to finish creating your account. "
        "It expires in " + mins + " minutes.\n\n"
        "If you didn't sign up for Debill, you can ignore this email.\n";

    // Username is escaped; the code is digits only.
    std::string safe_name;
    for (char ch : username) {
        switch (ch) {
            case '&': safe_name += "&amp;"; break;
            case '<': safe_name += "&lt;"; break;
            case '>': safe_name += "&gt;"; break;
            case '"': safe_name += "&quot;"; break;
            default: safe_name += ch;
        }
    }
    e.html =
        "<!doctype html><html><body style=\"margin:0;background:#eef2f5;font-family:Roboto,Arial,sans-serif;\">"
        "<table role=\"presentation\" width=\"100%\" cellpadding=\"0\" cellspacing=\"0\"><tr><td align=\"center\" style=\"padding:32px 16px;\">"
        "<table role=\"presentation\" width=\"100%\" style=\"max-width:440px;background:#ffffff;border-radius:22px;\" cellpadding=\"0\" cellspacing=\"0\">"
        "<tr><td style=\"background:#97c8ac;border-radius:22px 22px 0 0;padding:22px 28px;font-size:22px;font-weight:bold;color:#17543f;\">Debill</td></tr>"
        "<tr><td style=\"padding:28px;color:#1a1c1e;font-size:15px;line-height:1.5;\">"
        "<p style=\"margin:0 0 14px;\">Hi " + safe_name + ",</p>"
        "<p style=\"margin:0 0 18px;\">Enter this code in the app to finish creating your account:</p>"
        "<div style=\"font-size:34px;font-weight:bold;letter-spacing:8px;color:#1f6b52;background:#e5f1eb;"
        "border-radius:14px;padding:16px 0;text-align:center;\">" + code + "</div>"
        "<p style=\"margin:18px 0 0;color:#6b7178;font-size:13px;\">It expires in " + mins + " minutes. "
        "If you didn't sign up for Debill, you can ignore this email.</p>"
        "</td></tr></table></td></tr></table></body></html>";
    return e;
}

}  // namespace split::service
