// Experiment 2: the lost EOF.
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

using Clock = std::chrono::steady_clock;
static long ms_since(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}

static bool read_until_eof(int fd, int timeout_ms, long& elapsed, std::string& data) {
    auto start = Clock::now();
    for (;;) {
        long left = timeout_ms - ms_since(start);
        if (left <= 0) { elapsed = ms_since(start); return false; }
        pollfd p{fd, POLLIN, 0};
        int r = poll(&p, 1, static_cast<int>(left));
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) { elapsed = ms_since(start); return false; }
        char buf[256];
        ssize_t n = read(fd, buf, sizeof buf);
        if (n == 0) { elapsed = ms_since(start); return true; }
        if (n > 0) data.append(buf, static_cast<size_t>(n));
    }
}

static bool run_case(const char* name, bool close_own_write_end, int sleeper_ms, bool expect_eof_in_1s) {
    int fds[2];
    if (pipe(fds) != 0) { std::perror("pipe"); return false; }

    pid_t sleeper = -1;
    if (sleeper_ms > 0) {
        sleeper = fork();
        if (sleeper == 0) {
            close(fds[0]);
            usleep(static_cast<useconds_t>(sleeper_ms) * 1000);
            _exit(0);
        }
    }
    pid_t writer = fork();
    if (writer == 0) {
        close(fds[0]);
        const char msg[] = "hello";
        if (write(fds[1], msg, sizeof msg - 1) < 0) _exit(1);
        close(fds[1]);
        _exit(0);
    }
    if (close_own_write_end) close(fds[1]);

    long elapsed = 0;
    std::string data;
    bool eof = read_until_eof(fds[0], 1000, elapsed, data);
    std::printf("%-44s data=\"%s\"  EOF within 1 s: %-3s (waited %ld ms)\n", name, data.c_str(),
                eof ? "yes" : "NO", elapsed);

    bool as_predicted = (eof == expect_eof_in_1s);
    if (sleeper_ms > 0 && !eof) {
        long more = 0;
        std::string rest;
        bool late = read_until_eof(fds[0], 2000, more, rest);
        std::printf("%-44s ... EOF arrived later: %s (after %ld more ms)\n", "", late ? "yes" : "NO", more);
        as_predicted = as_predicted && late;
    }
    if (!close_own_write_end) close(fds[1]);
    close(fds[0]);
    waitpid(writer, nullptr, 0);
    if (sleeper > 0) waitpid(sleeper, nullptr, 0);
    return as_predicted;
}

int main() {
    alarm(30);
    bool ok = true;
    ok &= run_case("1. all unused write ends closed", true, 0, true);
    ok &= run_case("2. reader keeps its own write end open", false, 0, false);
    ok &= run_case("3. a sibling holds a copy for 1500 ms", true, 1500, false);
    std::printf("RESULT: %s\n", ok ? "EOF appears only when ALL write ends are closed" : "unexpected behaviour");
    return ok ? 0 : 1;
}
