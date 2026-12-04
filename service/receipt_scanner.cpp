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

// OCR often swaps look-alike characters inside numbers ("-§,99" for "-5,99",
// "1O.79" for "10.79"). Repairs the last token of the line, but only when it
// already looks like a price (has a digit and a decimal separator) and every
// character is a digit, separator or one of the known look-alikes.
std::string fixOcrDigits(const std::string& line) {
    size_t start = line.find_last_of(" \t");
    start = (start == std::string::npos) ? 0 : start + 1;
    std::string token = line.substr(start);

    bool has_digit = false;
    bool has_sep = false;
    std::string fixed;
    for (size_t i = 0; i < token.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(token[i]);
        if (std::isdigit(c)) {
            has_digit = true;
            fixed += token[i];
        } else if (c == '.' || c == ',') {
            has_sep = true;
            fixed += token[i];
        } else if (c == '-' || c == '\'') {
            fixed += token[i];
        } else if (c == 'O' || c == 'o') {
            fixed += '0';
        } else if (c == 'I' || c == 'l' || c == '|') {
            fixed += '1';
        } else if (c == 'S') {
            fixed += '5';
        } else if (c == 0xC2 && i + 1 < token.size() &&
                   static_cast<unsigned char>(token[i + 1]) == 0xA7) {  // "§"
            fixed += '5';
            ++i;
        } else if (c >= 0x80) {
            fixed += token[i];  // keep currency signs such as £ and €
        } else {
            return line;  // a real word, leave it alone
        }
    }
    if (!has_digit || !has_sep) return line;
    return line.substr(0, start) + fixed;
}

std::optional<PriceMatch> extractPrice(const std::string& raw_line) {
    const std::string line = fixOcrDigits(raw_line);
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
    // A short token followed by a wide gap is a quantity column, often misread
    // by OCR: "2    ULSD Sugar Free", "]     Rewards Card", "el     Chd MW Carvery".
    static const std::regex leading_column(R"(^\s*\S{1,3}\s{2,}(?=\S))");
    // Stray punctuation OCR picks up at the start of a line.
    static const std::regex leading_junk(R"(^[^A-Za-z0-9\x80-\xFF]+)");
    name = std::regex_replace(name, trailing_qty, "");
    name = std::regex_replace(name, trailing_mul, "");
    name = std::regex_replace(name, leading_qty, "");
    name = std::regex_replace(name, leading_column, "");
    name = std::regex_replace(name, leading_junk, "");
    // Curly quotes are UTF-8 (E2 80 98..9F), so strip them separately.
    while (name.size() >= 3 && static_cast<unsigned char>(name[0]) == 0xE2 &&
           static_cast<unsigned char>(name[1]) == 0x80 &&
           static_cast<unsigned char>(name[2]) >= 0x98 &&
           static_cast<unsigned char>(name[2]) <= 0x9F) {
        name.erase(0, 3);
        name = std::regex_replace(name, leading_junk, "");
    }

    // Drop trailing dots, dashes, "=", currency signs and colons between name and price.
    while (!name.empty()) {
        unsigned char c = static_cast<unsigned char>(name.back());
        if (std::isspace(c) || c == '.' || c == '-' || c == '_' || c == ':' || c == '*' ||
            c == '$' || c == '|' || c == '=') {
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


// Item text with its quantity pulled out.
struct ItemText {
    std::string name;
    int qty = 1;
    bool price_is_unit = false;  // "Coffee 2 x 3.50": the price shown is per unit
};

// Finds a quantity in the text before the price, in the layouts receipts use:
//   "2 x Croissant", "2    ULSD Sugar Free" (quantity column),
//   "Croissant 2 x 2.25" (then the line total), "Coffee 2 x" (then the unit
//   price), "Coffee x2", and a bare "2 x 1,80" detail line under the name.
ItemText parseItemText(const std::string& before) {
    static const std::regex trail_x_unit(R"(\s+(\d{1,3})\s*[xX*]\s*\d+(?:[.,]\d{1,2})?$)");
    static const std::regex trail_x(R"(\s+(\d{1,3})\s*[xX*]$)");
    static const std::regex trail_xn(R"(\s+[xX*]\s*(\d{1,3})$)");
    static const std::regex lead_x(R"(^(\d{1,3})\s*[xX*](?:\s+|(?=\d)))");
    static const std::regex lead_col(R"(^(\d{1,2})\s{2,}(?=\S))");

    ItemText r;
    std::string s = trim(before);
    // Drop separators between name and price ("=", ":", dots) so trailing patterns match.
    while (!s.empty() && (s.back() == '=' || s.back() == ':' || s.back() == '.' ||
                          std::isspace(static_cast<unsigned char>(s.back())))) {
        s.pop_back();
    }

    std::smatch m;
    int qty = 0;
    if (std::regex_search(s, m, trail_x_unit)) {
        qty = std::stoi(m[1].str());
        s.erase(static_cast<size_t>(m.position(0)));
    } else if (std::regex_search(s, m, trail_x)) {
        qty = std::stoi(m[1].str());
        r.price_is_unit = true;
        s.erase(static_cast<size_t>(m.position(0)));
    } else if (std::regex_search(s, m, trail_xn)) {
        qty = std::stoi(m[1].str());
        s.erase(static_cast<size_t>(m.position(0)));
    }
    if (std::regex_search(s, m, lead_x) || std::regex_search(s, m, lead_col)) {
        if (qty == 0) qty = std::stoi(m[1].str());
        s.erase(0, static_cast<size_t>(m.length(0)));
    }
    r.qty = qty > 0 ? qty : 1;
    r.name = cleanName(s);
    return r;
}

// Takes `discount` off items[begin..] in proportion to their prices, keeping
// every item above zero. Returns false (and changes nothing) if it doesn't fit.
bool spreadDiscount(std::vector<ScannedItem>& items, size_t begin, int64_t discount) {
    int64_t sum = 0;
    for (size_t i = begin; i < items.size(); ++i) sum += items[i].price_cents;
    if (begin >= items.size() || discount >= sum) return false;

    int64_t remaining = discount;
    for (size_t i = begin; i < items.size(); ++i) {
        int64_t cut = (i + 1 == items.size()) ? remaining : discount * items[i].price_cents / sum;
        cut = std::min(cut, items[i].price_cents - 1);
        items[i].price_cents -= cut;
        remaining -= cut;
    }
    // Leftover (only when the last item was tiny) comes off the largest item.
    while (remaining > 0) {
        auto largest = std::max_element(items.begin() + static_cast<long>(begin), items.end(),
                                        [](const ScannedItem& a, const ScannedItem& b) {
                                            return a.price_cents < b.price_cents;
                                        });
        int64_t cut = std::min(remaining, largest->price_cents - 1);
        if (cut <= 0) break;
        largest->price_cents -= cut;
        remaining -= cut;
    }
    return true;
}

}  // namespace

ScannedReceipt parseReceiptText(const std::string& text) {
    ScannedReceipt out;
    out.raw_text = text;

    std::istringstream in(text);
    std::string raw_line;
    std::string pending_name;  // a text-only line that may name the next price line
    bool after_total = false;
    bool in_summary = false;          // inside a "summary" / category breakdown block
    bool total_on_next_line = false;  // "Total" printed with its amount on the next line
    std::optional<int64_t> plain_total;  // "Total", "Skupaj", ...
    std::optional<int64_t> tax_total;    // "VAT Total", only used if no plain total
    std::vector<int64_t> bill_discounts;
    size_t last_line_start = 0;  // index of the first unit of the latest item line

    auto noteTotal = [](std::optional<int64_t>& slot, int64_t cents) {
        if (cents > 0 && (!slot || cents > *slot)) slot = cents;
    };

    while (std::getline(in, raw_line)) {
        std::string line = trim(raw_line);
        if (line.empty()) {
            // OCR often inserts blank lines inside an item, so keep pending_name.
            continue;
        }
        std::string lower = lowerAscii(line);
        auto price = extractPrice(line);

        if (!price) {
            if (!out.items.empty() && (lower.find("summary") != std::string::npos ||
                                       lower.find("povzetek") != std::string::npos)) {
                in_summary = true;
            }
            total_on_next_line = isTotalLine(lower) && !isNonItemLine(lower);
            // Remember possible item names that sit on their own line.
            pending_name = (letterCount(line) >= 2 && !isNonItemLine(lower)) ? line : "";
            continue;
        }

        if (total_on_next_line && letterCount(cleanName(price->before)) < 2) {
            noteTotal(plain_total, price->cents);
            total_on_next_line = false;
            after_total = true;
            pending_name.clear();
            continue;
        }
        total_on_next_line = false;

        if (isTotalLine(lower)) {
            noteTotal(isNonItemLine(lower) ? tax_total : plain_total, price->cents);
            after_total = true;
            pending_name.clear();
            continue;
        }

        // Everything after the total is payment info (cash, change, card, tax table),
        // and summary blocks repeat the items grouped by category.
        if (after_total || in_summary || isSubtotalLine(lower) || isNonItemLine(lower)) {
            pending_name.clear();
            continue;
        }

        ItemText item = parseItemText(price->before);
        if (letterCount(item.name) < 2) {
            // e.g. "2 x 1,80   3,60" under a "Cappuccino" line: the name is the line above.
            if (pending_name.empty()) continue;
            item.name = cleanName(pending_name);
        }
        pending_name.clear();

        if (price->cents < 0) {
            // A line discount comes right after its item (all units of it). One that is
            // bigger than that (a voucher, "kids eat for £1") is for the whole bill.
            if (!spreadDiscount(out.items, last_line_start, -price->cents)) {
                bill_discounts.push_back(-price->cents);
            }
            continue;
        }
        if (price->cents == 0) continue;

        int64_t line_total = item.price_is_unit ? price->cents * item.qty : price->cents;
        int qty = item.qty;
        // A huge quantity or a per-unit price under 0.10 is almost always an OCR misread.
        if (qty > 20 || line_total / qty < 10) {
            if (qty > 1) {
                out.warnings.push_back("Kept \"" + item.name + "\" as one line; quantity " +
                                       std::to_string(qty) + " looks like a misread");
            }
            qty = 1;
            line_total = price->cents;
        }

        // One row per unit so each person can claim exactly what they had.
        last_line_start = out.items.size();
        int64_t base = line_total / qty;
        int64_t extra = line_total % qty;  // first units absorb leftover cents
        for (int u = 0; u < qty; ++u) {
            out.items.push_back(ScannedItem{item.name, base + (u < extra ? 1 : 0)});
        }
    }

    out.total_cents = plain_total ? plain_total : tax_total;

    // Spread bill-level discounts over all items in proportion to their price,
    // so nobody's share is wiped out and claim totals still add up.
    for (int64_t discount : bill_discounts) {
        if (!spreadDiscount(out.items, 0, discount)) {
            out.warnings.push_back("Ignored a discount of " + formatCents(discount) +
                                   " that is larger than the items it would apply to");
            continue;
        }
        out.warnings.push_back("A discount of " + formatCents(discount) +
                               " was spread across all items; move it to the right item if needed");
    }
    out.items_sum_cents = 0;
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

namespace {

struct ProcessResult {
    bool started = false;  // false if the program could not be executed (not installed)
    bool timed_out = false;
    int exit_code = -1;
    std::string out;
};

// Runs a program directly (no shell), capturing stdout; stderr is discarded.
ProcessResult runProcess(std::vector<std::string> args, int timeout_seconds) {
    ProcessResult r;
    int out_pipe[2];
    if (pipe(out_pipe) != 0) return r;

    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return r;
    }
    if (pid == 0) {
        dup2(out_pipe[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) dup2(devnull, STDERR_FILENO);
        close(out_pipe[0]);
        close(out_pipe[1]);
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }

    close(out_pipe[1]);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
    char buf[4096];
    while (true) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (remaining <= 0) {
            r.timed_out = true;
            break;
        }
        pollfd pfd{out_pipe[0], POLLIN, 0};
        int pr = poll(&pfd, 1, static_cast<int>(remaining));
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) {
            r.timed_out = (pr == 0);
            break;
        }
        ssize_t n = read(out_pipe[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;  // EOF
        r.out.append(buf, static_cast<size_t>(n));
    }
    close(out_pipe[0]);

    if (r.timed_out) kill(pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    r.started = r.exit_code != 127;
    return r;
}

// Creates an empty temp file and deletes it when it goes out of scope.
struct TempFile {
    std::string path;
    bool ok = false;
    TempFile() {
        const char* tmpdir = std::getenv("TMPDIR");
        std::string tmpl =
            std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/split-receipt-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        int fd = mkstemp(buf.data());
        if (fd >= 0) {
            close(fd);
            path = buf.data();
            ok = true;
        }
    }
    ~TempFile() {
        if (ok) unlink(path.c_str());
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
};

bool writeAll(const std::string& path, const std::string& bytes) {
    int fd = open(path.c_str(), O_WRONLY | O_TRUNC);
    if (fd < 0) return false;
    size_t written = 0;
    while (written < bytes.size()) {
        ssize_t n = write(fd, bytes.data() + written, bytes.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        written += static_cast<size_t>(n);
    }
    close(fd);
    return true;
}

// Cleans up a phone photo for OCR with ImageMagick: grayscale, scale to a
// width Tesseract reads well (small photos get upscaled), then divide by a
// blurred copy of itself, which flattens shadows and uneven lighting.
// Tries "magick" (ImageMagick 7) and then "convert" (ImageMagick 6).
// Returns false if neither is installed or both fail.
bool preprocessImage(const std::string& in, const std::string& out, int width, int blur,
                     int timeout_seconds) {
    for (const char* bin : {"magick", "convert"}) {
        auto r = runProcess({bin, in, "-auto-orient", "-colorspace", "Gray", "-resize",
                             std::to_string(width) + "x", "(", "+clone", "-blur",
                             "0x" + std::to_string(blur), ")", "-compose", "Divide_Src",
                             "-composite", "-normalize", "png:" + out},
                            timeout_seconds);
        if (r.started && !r.timed_out && r.exit_code == 0) return true;
    }
    return false;
}

OcrResult ocrFile(const std::string& path, const OcrConfig& config) {
    OcrResult result;
    auto r = runProcess({config.tesseract_path, path, "stdout", "-l", config.language,
                         "--psm", "4",  // single column of variable-size text: suits receipts
                         "-c", "preserve_interword_spaces=1"},
                        config.timeout_seconds);
    if (!r.started) {
        result.error = "Tesseract is not installed on the server (could not run '" +
                       config.tesseract_path + "')";
    } else if (r.timed_out) {
        result.error = "OCR timed out";
    } else if (r.exit_code != 0) {
        result.error = "Tesseract could not read the image";
    } else {
        result.text = std::move(r.out);
        result.ok = true;
    }
    return result;
}

bool addsUp(const ScannedReceipt& r) {
    return r.total_cents && !r.items.empty() && *r.total_cents == r.items_sum_cents;
}

// True if `a` is a better reading than `b`: it found a total, the items are
// closer to that total, and then it found more items.
bool betterReading(const ScannedReceipt& a, const ScannedReceipt& b) {
    if (a.total_cents.has_value() != b.total_cents.has_value()) return a.total_cents.has_value();
    if (a.total_cents && b.total_cents) {
        int64_t da = std::llabs(*a.total_cents - a.items_sum_cents);
        int64_t db = std::llabs(*b.total_cents - b.items_sum_cents);
        if (da != db) return da < db;
    }
    return a.items.size() > b.items.size();
}

}  // namespace

OcrResult runTesseract(const std::string& image_bytes, const OcrConfig& config) {
    TempFile original;
    if (!original.ok || !writeAll(original.path, image_bytes)) {
        OcrResult result;
        result.error = "Could not store the image for OCR";
        return result;
    }
    return ocrFile(original.path, config);
}

ScanResult scanReceiptImage(const std::string& image_bytes, const OcrConfig& config) {
    ScanResult result;

    TempFile original;
    TempFile cleaned;
    if (!original.ok || !cleaned.ok || !writeAll(original.path, image_bytes)) {
        result.error = "Could not store the image for OCR";
        return result;
    }

    // OCR misreads different digits depending on scale and smoothing, so try a
    // few settings and stop at the first reading whose items match the printed
    // total. The first setting alone gets most receipts right.
    struct Variant {
        int width;
        int blur;
    };
    const Variant variants[] = {{1200, 12}, {1800, 12}, {1500, 20}};

    std::optional<ScannedReceipt> best;
    bool preprocessed_any = false;
    std::string last_error;

    if (config.preprocess) {
        for (const auto& v : variants) {
            if (!preprocessImage(original.path, cleaned.path, v.width, v.blur,
                                 config.timeout_seconds)) {
                break;  // ImageMagick missing or failing: fall back to the raw photo
            }
            preprocessed_any = true;
            auto ocr = ocrFile(cleaned.path, config);
            if (!ocr.ok) {
                last_error = ocr.error;
                if (ocr.error.find("not installed") != std::string::npos) break;
                continue;
            }
            auto parsed = parseReceiptText(ocr.text);
            if (!best || betterReading(parsed, *best)) best = std::move(parsed);
            if (addsUp(*best)) break;
        }
    }

    std::vector<std::string> extra_warnings;
    if (!preprocessed_any) {
        auto ocr = ocrFile(original.path, config);
        if (!ocr.ok) {
            result.error = ocr.error;
            return result;
        }
        best = parseReceiptText(ocr.text);
        if (config.preprocess) {
            extra_warnings.push_back(
                "ImageMagick is not installed on the server, so the photo was read as-is; "
                "install it for much better results on shadowed or small photos");
        }
    }

    if (!best) {
        result.error = last_error.empty() ? "Could not read the image" : last_error;
        return result;
    }
    best->warnings.insert(best->warnings.begin(), extra_warnings.begin(), extra_warnings.end());
    result.receipt = std::move(*best);
    result.ok = true;
    return result;
}

}  // namespace split::service
