#include "subprocess.hpp"

#include <cerrno>
#include <chrono>
#include <cstdlib>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace split::service {

ProcessResult runProcess(std::vector<std::string> args, int timeout_seconds, bool merge_stderr) {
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
        if (merge_stderr) {
            dup2(out_pipe[1], STDERR_FILENO);
        } else {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) dup2(devnull, STDERR_FILENO);
        }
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

TempFile::TempFile() {
    const char* tmpdir = std::getenv("TMPDIR");
    std::string tmpl = std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/split-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    int fd = mkstemp(buf.data());  // mkstemp creates the file with mode 0600
    if (fd >= 0) {
        close(fd);
        path = buf.data();
        ok = true;
    }
}

TempFile::~TempFile() {
    if (ok) unlink(path.c_str());
}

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

}  // namespace split::service
