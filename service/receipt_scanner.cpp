#include "receipt_scanner.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <sstream>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace split::service {
namespace {

// ---------- text helpers ----------

std::string trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

// ASCII-only lowercase; UTF-8 bytes (>= 0x80) are left untouched.
std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool containsAny(const std::string& haystack, std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
        if (haystack.find(n) != std::string::npos) return true;
    }
    return false;
}

// Counts letters: ASCII letters plus any UTF-8 lead byte (so "Čaj" or "커피" count).
int letterCount(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if (std::isalpha(c) || c >= 0xC0) ++n;
    }
    return n;
}

// ---------- line classification ----------

bool isSubtotalLine(const std::string& lower) {
    return containsAny(lower, {"subtotal", "sub total", "sub-total", "zwischensumme",
                               "medvsota", "\xEC\x86\x8C\xEA\xB3\x84" /* 소계 */});
}

bool isTotalLine(const std::string& lower) {
    if (isSubtotalLine(lower)) return false;
    return containsAny(lower, {"total", "amount due", "balance due", "to pay", "za pla",
                               "skupaj", "znesek", "summe", "gesamt",
                               "\xED\x95\xA9\xEA\xB3\x84" /* 합계 */,
                               "\xEC\xB4\x9D\xEC\x95\xA1" /* 총액 */,
                               "\xEA\xB2\xB0\xEC\xA0\x9C" /* 결제 */});
}

// Splits on anything that is not an ASCII letter, so "VAT 22%" -> {"vat"}.
std::vector<std::string> asciiWords(const std::string& lower) {
    std::vector<std::string> words;
    std::string cur;
    for (char c : lower) {
        if (c >= 'a' && c <= 'z') {
            cur += c;
        } else if (!cur.empty()) {
            words.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) words.push_back(cur);
    return words;
}

// Lines that carry a price but are not something anyone ordered.
bool isNonItemLine(const std::string& lower) {
    // Whole-word match, so "Taxi" or "Cardamom bun" stay items.
    static const char* const kWords[] = {
        "tax", "vat", "ddv", "mwst", "ust", "osnova", "rounding", "cash", "change",
        "tendered", "card", "visa", "mastercard", "maestro", "amex", "payment", "paid",
        "gotovina", "kartica", "bargeld", "kreditkarte",
    };
    for (const auto& w : asciiWords(lower)) {
        for (const char* k : kWords) {
            if (w == k) return true;
        }
    }
    return containsAny(lower, {"vra\xC4\x8Dilo" /* vračilo */, "r\xC3\xBC" "ckgeld" /* rückgeld */,
                               "\xEB\xB6\x80\xEA\xB0\x80\xEC\x84\xB8" /* 부가세 */,
                               "\xEC\xB9\xB4\xEB\x93\x9C" /* 카드 */,
                               "\xED\x98\x84\xEA\xB8\x88" /* 현금 */});
}

// ---------- price extraction ----------

struct PriceMatch {
    int64_t cents = 0;        // signed; negative for discounts
    std::string before;       // text before the price (the item name)
};

// A price is the last token on the line: optional minus, digits with optional
// thousands separators, a decimal separator and exactly two decimals, then an
// optional trailing minus (common on EU receipts for discounts) and an
// optional short currency / tax-class marker such as "EUR", "€" or "A".
const std::regex& priceRegex() {
    static const std::regex re(
        R"((^|[\s:*$\x80-\xFF])(-?)\s?((?:\d{1,3}(?:[.,']\d{3})+)|\d+)[.,](\d{2})(-?)\s*(?:[A-Za-z]{1,3}|\xE2\x82\xAC|\$)?\s*$)",
        std::regex::ECMAScript);
    return re;
}

std::optional<PriceMatch> extractPrice(const std::string& line) {
    std::smatch m;
    if (!std::regex_search(line, m, priceRegex())) return std::nullopt;

    std::string int_digits;
    for (char c : m[3].str()) {
        if (std::isdigit(static_cast<unsigned char>(c))) int_digits += c;
    }
    if (int_digits.empty() || int_digits.size() > 9) return std::nullopt;

    int64_t cents = std::stoll(int_digits) * 100 + std::stoll(m[4].str());
    if (m[2].length() > 0 || m[5].length() > 0) cents = -cents;

    PriceMatch pm;
    pm.cents = cents;
    pm.before = line.substr(0, static_cast<size_t>(m.position(0))) + m[1].str();
    return pm;
}

// Strips quantity noise and filler from an item name:
// "2 x Cappuccino 2 x 1,80" -> "Cappuccino", "Burger ......." -> "Burger".
std::string cleanName(std::string name) {
    static const std::regex trailing_qty(R"(\s+\d+(?:[.,]\d+)?\s*[xX*]\s*\d+(?:[.,]\d{1,2})?\s*$)");
    static const std::regex trailing_mul(R"(\s+[xX*]\s*\d+\s*$)");
    static const std::regex leading_qty(R"(^\s*\d+\s*[xX*]\s+)");
    name = std::regex_replace(name, trailing_qty, "");
    name = std::regex_replace(name, trailing_mul, "");
    name = std::regex_replace(name, leading_qty, "");

    // Drop trailing dots, dashes, currency signs and colons left between name and price.
    while (!name.empty()) {
        unsigned char c = static_cast<unsigned char>(name.back());
        if (std::isspace(c) || c == '.' || c == '-' || c == '_' || c == ':' || c == '*' ||
            c == '$' || c == '|') {
            name.pop_back();
        } else {
            break;
        }
    }
    // Remove a trailing euro sign (UTF-8 E2 82 AC).
    if (name.size() >= 3 && name.compare(name.size() - 3, 3, "\xE2\x82\xAC") == 0) {
        name.erase(name.size() - 3);
    }

    // Collapse runs of whitespace.
    std::string out;
    bool prev_space = false;
    for (char c : trim(name)) {
        bool sp = std::isspace(static_cast<unsigned char>(c));
        if (sp && prev_space) continue;
        out += sp ? ' ' : c;
        prev_space = sp;
    }
    return out;
}

std::string formatCents(int64_t cents) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s%lld.%02lld", cents < 0 ? "-" : "",
                  static_cast<long long>(std::llabs(cents) / 100),
                  static_cast<long long>(std::llabs(cents) % 100));
    return buf;
}

}  // namespace

ScannedReceipt parseReceiptText(const std::string& text) {
    ScannedReceipt out;
    out.raw_text = text;

    std::istringstream in(text);
    std::string raw_line;
    std::string pending_name;  // a text-only line that may name the next price line
    bool after_total = false;

    while (std::getline(in, raw_line)) {
        std::string line = trim(raw_line);
        if (line.empty()) {
            // OCR often inserts blank lines inside an item, so keep pending_name.
            continue;
        }
        std::string lower = lowerAscii(line);
        auto price = extractPrice(line);

        if (!price) {
            // Remember possible item names that sit on their own line.
            pending_name = (letterCount(line) >= 2 && !isNonItemLine(lower)) ? line : "";
            continue;
        }

        if (isTotalLine(lower)) {
            if (price->cents > 0 && (!out.total_cents || price->cents > *out.total_cents)) {
                out.total_cents = price->cents;
            }
            after_total = true;
            pending_name.clear();
            continue;
        }

        // Everything after the total is payment info (cash, change, card, tax table).
        if (after_total || isSubtotalLine(lower) || isNonItemLine(lower)) {
            pending_name.clear();
            continue;
        }

        std::string name = cleanName(price->before);
        if (letterCount(name) < 2) {
            // e.g. "2 x 1,80   3,60" under a "Cappuccino" line.
            if (pending_name.empty()) continue;
            name = cleanName(pending_name);
        }
        pending_name.clear();

        if (price->cents < 0) {
            // Discount: take it off the previous item.
            if (!out.items.empty() && out.items.back().price_cents + price->cents > 0) {
                out.items.back().price_cents += price->cents;
            } else {
                out.warnings.push_back("Ignored a discount of " + formatCents(-price->cents) +
                                       " that could not be matched to an item");
            }
            continue;
        }
        if (price->cents == 0) continue;

        out.items.push_back(ScannedItem{name, price->cents});
    }

    for (const auto& it : out.items) out.items_sum_cents += it.price_cents;

    if (out.items.empty()) {
        out.warnings.push_back("No line items were recognised; try a sharper, well-lit photo");
    }
    if (!out.total_cents) {
        out.warnings.push_back("No total line found on the receipt; check the items against it");
    } else if (*out.total_cents != out.items_sum_cents && !out.items.empty()) {
        int64_t diff = *out.total_cents - out.items_sum_cents;
        out.warnings.push_back("Items add up to " + formatCents(out.items_sum_cents) +
                               " but the receipt total is " + formatCents(*out.total_cents) +
                               " (difference " + formatCents(diff) + ")");
    }
    return out;
}

OcrResult runTesseract(const std::string& image_bytes, const OcrConfig& config) {
    OcrResult result;

    const char* tmpdir = std::getenv("TMPDIR");
    std::string tmpl = std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/split-receipt-XXXXXX";
    std::vector<char> path(tmpl.begin(), tmpl.end());
    path.push_back('\0');

    int fd = mkstemp(path.data());
    if (fd < 0) {
        result.error = "Could not create a temporary file for the image";
        return result;
    }
    struct TempGuard {
        const char* p;
        ~TempGuard() { unlink(p); }
    } guard{path.data()};

    size_t written = 0;
    while (written < image_bytes.size()) {
        ssize_t n = write(fd, image_bytes.data() + written, image_bytes.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            result.error = "Could not write the image to disk";
            return result;
        }
        written += static_cast<size_t>(n);
    }
    close(fd);

    int out_pipe[2];
    if (pipe(out_pipe) != 0) {
        result.error = "Could not start OCR";
        return result;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        result.error = "Could not start OCR";
        return result;
    }

    if (pid == 0) {
        // Child: stdout -> pipe, stderr -> /dev/null, then exec tesseract directly (no shell).
        dup2(out_pipe[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) dup2(devnull, STDERR_FILENO);
        close(out_pipe[0]);
        close(out_pipe[1]);

        std::vector<std::string> args = {
            config.tesseract_path, path.data(), "stdout",
            "-l", config.language,
            "--psm", "4",  // single column of variable-size text: suits receipts
            "-c", "preserve_interword_spaces=1",
        };
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }

    close(out_pipe[1]);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(config.timeout_seconds);
    bool timed_out = false;
    char buf[4096];

    while (true) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (remaining <= 0) {
            timed_out = true;
            break;
        }
        pollfd pfd{out_pipe[0], POLLIN, 0};
        int pr = poll(&pfd, 1, static_cast<int>(remaining));
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) {
            timed_out = (pr == 0);
            break;
        }
        ssize_t n = read(out_pipe[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;  // EOF
        result.text.append(buf, static_cast<size_t>(n));
    }
    close(out_pipe[0]);

    if (timed_out) kill(pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    if (timed_out) {
        result.error = "OCR timed out";
        return result;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        result.error = WIFEXITED(status) && WEXITSTATUS(status) == 127
                           ? "Tesseract is not installed on the server (could not run '" +
                                 config.tesseract_path + "')"
                           : "Tesseract could not read the image";
        return result;
    }
    result.ok = true;
    return result;
}

}  // namespace split::service
