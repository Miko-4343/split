#include "server.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char* argv[]) {
    split::api::ServerConfig cfg;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            cfg.port = std::stoi(argv[++i]);
        } else if (arg == "--host" && i + 1 < argc) {
            cfg.host = argv[++i];
        } else if (arg == "--db" && i + 1 < argc) {
            cfg.db_path = argv[++i];
        } else if (arg == "--schema" && i + 1 < argc) {
            cfg.schema_path = argv[++i];
        } else if (arg == "--help") {
            std::cout << "Usage: split_server [--host 0.0.0.0] [--port 8080] "
                         "[--db data/split.db] [--schema data/schema.sql]\n";
            return 0;
        }
    }

    return split::api::runServer(cfg);
}