#pragma once

#include <string>
#include <vector>

namespace split::service {

struct ProcessResult {
    bool started = false;  // false if the program could not be executed (not installed)
    bool timed_out = false;
    int exit_code = -1;
    std::string out;       // stdout (plus stderr when requested)
};

// Runs a program directly (no shell), capturing stdout. stderr is discarded,
// or merged into `out` when merge_stderr is true.
ProcessResult runProcess(std::vector<std::string> args, int timeout_seconds,
                         bool merge_stderr = false);

// Creates an empty, private (0600) temp file and deletes it when it goes out of scope.
struct TempFile {
    std::string path;
    bool ok = false;
    TempFile();
    ~TempFile();
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
};

bool writeAll(const std::string& path, const std::string& bytes);

}  // namespace split::service
