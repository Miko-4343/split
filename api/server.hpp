#pragma once

#include <cstdint>
#include <string>

namespace split::api {

struct ServerConfig {
    std::string host = "0.0.0.0";
    int port = 8080;
    std::string db_path = "data/split.db";
    std::string schema_path = "data/schema.sql";
    // Receipt scanning (POST /bills/scan) shells out to the Tesseract CLI.
    std::string tesseract_path = "tesseract";
    std::string ocr_lang = "eng";
};

int runServer(const ServerConfig& config);

}  // namespace split::api