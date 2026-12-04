#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace split::service {

struct ScannedItem {
    std::string name;
    int64_t price_cents = 0;
};

struct ScannedDiscount {
    std::string name;
    int64_t amount_cents = 0;  // positive: the amount taken off
    // Best guess at which item it belongs to (all items with this name), or
    // empty when it looks like a whole-bill discount such as a voucher.
    std::optional<std::string> applies_to;
};

struct ScannedReceipt {
    std::vector<ScannedItem> items;          // prices before discounts
    std::vector<ScannedDiscount> discounts;
    // Items minus discounts: what should match the printed total.
    int64_t items_sum_cents = 0;
    // Total printed on the receipt, if a "total" line was found.
    std::optional<int64_t> total_cents;
    std::vector<std::string> warnings;
    std::string raw_text;
};

// Turns OCR text into line items and a total using plain heuristics:
// a line ending in a price is an item, a line with a "total" keyword is the
// total, and tax / payment / change lines are skipped. Pure function, no OCR
// dependency, so it can be unit-tested directly.
ScannedReceipt parseReceiptText(const std::string& text);

struct OcrConfig {
    std::string tesseract_path = "tesseract";  // looked up on PATH
    std::string language = "eng";              // e.g. "eng", "eng+slv", "kor"
    int timeout_seconds = 30;
    // Clean up the photo with ImageMagick first (upscale, remove shadows).
    // Skipped with a warning if ImageMagick is not installed.
    bool preprocess = true;
};

struct OcrResult {
    bool ok = false;
    std::string text;
    std::string error;
};

// Runs the Tesseract CLI on raw image bytes (PNG, JPEG, ...) as-is and returns
// the recognised text. No shell is used.
OcrResult runTesseract(const std::string& image_bytes, const OcrConfig& config);

struct ScanResult {
    bool ok = false;
    std::string error;
    ScannedReceipt receipt;
};

// Full pipeline for a receipt photo: ImageMagick cleanup (if installed and
// enabled), Tesseract, then parseReceiptText. Tries up to three cleanup
// settings and keeps the reading whose items best match the printed total.
ScanResult scanReceiptImage(const std::string& image_bytes, const OcrConfig& config);

}  // namespace split::service
