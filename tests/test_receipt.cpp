#include "service/receipt_scanner.hpp"

#include <cassert>
#include <iostream>
#include <string>

using split::service::parseReceiptText;
using split::service::ScannedReceipt;

namespace {

void expectItem(const ScannedReceipt& r, size_t idx, const std::string& name, int64_t cents) {
    if (idx >= r.items.size() || r.items[idx].name != name || r.items[idx].price_cents != cents) {
        std::cerr << "item " << idx << ": expected '" << name << "' " << cents << ", got ";
        if (idx < r.items.size()) {
            std::cerr << "'" << r.items[idx].name << "' " << r.items[idx].price_cents;
        } else {
            std::cerr << "nothing";
        }
        std::cerr << "\n";
        assert(false);
    }
}

void testEnglishReceipt() {
    auto r = parseReceiptText(
        "THE CORNER CAFE\n"
        "123 Main St  Tel 555-0199\n"
        "12/03/2026 18:42\n"
        "\n"
        "Cappuccino            3.50\n"
        "2 x Croissant 2 x 2.25    4.50\n"
        "Club sandwich ....... 9.90 A\n"
        "Taxi voucher          12.00\n"
        "Subtotal              29.90\n"
        "VAT 9%                 2.69\n"
        "TOTAL                 32.59\n"
        "Cash                  40.00\n"
        "Change                 7.41\n");
    assert(r.items.size() == 4);
    expectItem(r, 0, "Cappuccino", 350);
    expectItem(r, 1, "Croissant", 450);
    expectItem(r, 2, "Club sandwich", 990);
    expectItem(r, 3, "Taxi voucher", 1200);  // "Taxi" must not be read as "tax"
    assert(r.items_sum_cents == 2990);
    assert(r.total_cents && *r.total_cents == 3259);
    assert(r.warnings.size() == 1);  // items vs total mismatch (VAT on top)
}

void testSlovenianReceipt() {
    // Comma decimals, euro signs, a trailing-minus discount and a name on its own line.
    auto r = parseReceiptText(
        "Gostilna Pri Mihi d.o.o.\n"
        "Datum: 04.12.2026\n"
        "Pivo Laško 0,5l       3,20 €\n"
        "Pica Margerita        9,50 €\n"
        "Popust 10%            0,95-\n"
        "Čaj z medom\n"
        "  2 x 1,80            3,60\n"
        "SKUPAJ EUR           15,35\n"
        "DDV 22%               2,77\n"
        "Kartica              15,35\n");
    assert(r.items.size() == 3);
    expectItem(r, 0, "Pivo Laško 0,5l", 320);
    expectItem(r, 1, "Pica Margerita", 855);  // 9,50 minus the 0,95 discount
    expectItem(r, 2, "Čaj z medom", 360);
    assert(r.total_cents && *r.total_cents == 1535);
    assert(r.items_sum_cents == 1535);
    assert(r.warnings.empty());
}

void testThousandsAndNoTotal() {
    auto r = parseReceiptText(
        "Laptop stand        1,249.00\n"
        "USB-C cable            19.99\n");
    assert(r.items.size() == 2);
    expectItem(r, 0, "Laptop stand", 124900);
    expectItem(r, 1, "USB-C cable", 1999);
    assert(!r.total_cents);
    assert(r.warnings.size() == 1);  // no total found
}

void testDatesAndPhonesAreNotPrices() {
    auto r = parseReceiptText(
        "Date 12.05.26\n"
        "Tel 01 234 56 78\n"
        "Receipt no 4421\n");
    assert(r.items.empty());
}

void testEmpty() {
    auto r = parseReceiptText("");
    assert(r.items.empty());
    assert(!r.total_cents);
    assert(r.warnings.size() == 2);
}

}  // namespace

int main() {
    testEnglishReceipt();
    testSlovenianReceipt();
    testThousandsAndNoTotal();
    testDatesAndPhonesAreNotPrices();
    testEmpty();
    std::cout << "test_receipt: all tests passed\n";
    return 0;
}
