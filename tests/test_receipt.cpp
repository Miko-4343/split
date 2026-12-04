#include "service/receipt_scanner.hpp"

#include <cassert>
#include <iostream>
#include <optional>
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
    assert(r.items.size() == 5);
    expectItem(r, 0, "Cappuccino", 350);
    expectItem(r, 1, "Croissant", 225);  // "2 x Croissant" -> one row per croissant
    expectItem(r, 2, "Croissant", 225);
    expectItem(r, 3, "Club sandwich", 990);
    expectItem(r, 4, "Taxi voucher", 1200);  // "Taxi" must not be read as "tax"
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
    assert(r.items.size() == 4);
    expectItem(r, 0, "Pivo Laško 0,5l", 320);
    expectItem(r, 1, "Pica Margerita", 950);  // price before the discount
    expectItem(r, 2, "Čaj z medom", 180);     // "2 x 1,80" on the next line
    expectItem(r, 3, "Čaj z medom", 180);
    assert(r.total_cents && *r.total_cents == 1535);
    assert(r.discounts.size() == 1);
    assert(r.discounts[0].name == "Popust 10%" && r.discounts[0].amount_cents == 95);
    assert(r.discounts[0].applies_to == std::optional<std::string>("Pica Margerita"));
    assert(r.items_sum_cents == 1535);  // net of the discount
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

void testUkPubReceipt() {
    // Quantity column, "=" before prices, zero-price lines, a voucher bigger than the
    // item above it, a category summary block, and "VAT Total" before the real total.
    auto r = parseReceiptText(
        "MOAOrderPad 19919\n"
        "Jen                11 Apr 2025 18:25\n"
        "Table: 23 c: 2         ORDER #: 4706\n"
        "2    ULSD Sugar Free      =    8.20\n"
        "]    Chd MW Carvery       =    6.99\n"
        "}    Midweek Carvery      = 10.79\n"
        "1    Childs Ice Cream     =    2.00\n"
        "1    Rewards Card         =    0.00\n"
        "1    TBY KEF£1            =    0.00\n"
        "     TBY KEF£1 1P         =   -§,99\n"   // OCR misread of -5,99
        "Product Group Summary\n"
        "Wet                          8.20\n"
        "Food And Drink              13.79\n"
        "20% VAT Net                 18.32\n"
        "20% VAT                      3.67\n"
        "20% VAT Total               21.98\n"   // misread; the real total wins
        "Total              £21.99\n");
    assert(r.items.size() == 5);  // 2 x ULSD Sugar Free becomes two rows
    assert(r.items[0].name == "ULSD Sugar Free");
    assert(r.items[1].name == "ULSD Sugar Free");
    assert(r.items[0].price_cents == r.items[1].price_cents);
    assert(r.items[2].name == "Chd MW Carvery");
    assert(r.items[3].name == "Midweek Carvery");
    assert(r.items[4].name == "Childs Ice Cream");
    assert(r.total_cents && *r.total_cents == 2199);
    // The voucher is bigger than the item above it: a whole-bill discount.
    assert(r.discounts.size() == 1);
    assert(r.discounts[0].amount_cents == 599);
    assert(!r.discounts[0].applies_to.has_value());
    assert(r.items_sum_cents == 2199);  // 27.98 of items minus the 5.99 voucher
    for (const auto& it : r.items) assert(it.price_cents > 0);
    assert(r.warnings.empty());
}

void testTotalOnNextLine() {
    auto r = parseReceiptText(
        "Soup            4.50\n"
        "Bread           1.50\n"
        "TOTAL\n"
        "£6.00\n"
        "Cash           10.00\n");
    assert(r.items.size() == 2);
    assert(r.total_cents && *r.total_cents == 600);
    assert(r.warnings.empty());
}

void testOrderSummaryHeading() {
    // A "summary" heading before any items must not hide them.
    auto r = parseReceiptText(
        "Order summary\n"
        "Burger          9.00\n"
        "Fries           3.00\n"
        "Total          12.00\n");
    assert(r.items.size() == 2);
    assert(r.warnings.empty());
}

void testQuantities() {
    auto r = parseReceiptText(
        "3 x Beer               13.50\n"   // leading "N x", price is the line total
        "Coffee 2 x             3.50\n"    // "N x" right before the price: unit price
        "Wings x2               9.00\n"    // trailing "xN"
        "3    Lemonade          10.00\n"   // quantity column, cents don't divide evenly
        "2 x Pizza              20.00\n"
        "Discount               2.00-\n"   // line discount covers both pizzas
        "25   Napkins           0.50\n"    // 2 cents each: a misread, keep as one line
        "Total                  58.00\n");
    assert(r.items.size() == 13);
    for (int i = 0; i < 3; ++i) expectItem(r, i, "Beer", 450);
    expectItem(r, 3, "Coffee", 350);
    expectItem(r, 4, "Coffee", 350);
    expectItem(r, 5, "Wings", 450);
    expectItem(r, 6, "Wings", 450);
    expectItem(r, 7, "Lemonade", 334);
    expectItem(r, 8, "Lemonade", 333);
    expectItem(r, 9, "Lemonade", 333);
    expectItem(r, 10, "Pizza", 1000);
    expectItem(r, 11, "Pizza", 1000);
    assert(r.discounts.size() == 1);
    assert(r.discounts[0].applies_to == std::optional<std::string>("Pizza"));
    expectItem(r, 12, "Napkins", 50);
    assert(r.items_sum_cents == 5800);
    assert(r.total_cents && *r.total_cents == 5800);
    assert(r.warnings.size() == 1);  // the napkins quantity note
}

void testDiscountsWithoutMinus() {
    // Discount keywords mark a line as a discount even without a minus sign.
    // ("voucher" is not one: "Gift voucher 20.00" is something bought.)
    auto r = parseReceiptText(
        "Burger                 12.00\n"
        "Burger discount         2.00\n"   // fits the burger: belongs to it
        "Fries                   4.00\n"
        "Coupon                  5.00\n"   // bigger than the fries: whole bill
        "Coffee                  3.00\n"   // "off" inside "Coffee" is not a keyword
        "Total                  12.00\n");
    assert(r.items.size() == 3);
    expectItem(r, 0, "Burger", 1200);
    expectItem(r, 1, "Fries", 400);
    expectItem(r, 2, "Coffee", 300);
    assert(r.discounts.size() == 2);
    assert(r.discounts[0].name == "Burger discount" && r.discounts[0].amount_cents == 200);
    assert(r.discounts[0].applies_to == std::optional<std::string>("Burger"));
    assert(r.discounts[1].name == "Coupon" && r.discounts[1].amount_cents == 500);
    assert(!r.discounts[1].applies_to.has_value());
    assert(r.items_sum_cents == 1200);
    assert(r.warnings.empty());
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
    testUkPubReceipt();
    testTotalOnNextLine();
    testOrderSummaryHeading();
    testQuantities();
    testDiscountsWithoutMinus();
    testEmpty();
    std::cout << "test_receipt: all tests passed\n";
    return 0;
}
