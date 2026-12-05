// Experiment 3: big reply and the order of waiting.
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using Clock = std::chrono::steady_clock;
static long ms_since(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}
constexpr size_t kBytes = 1 << 20;

static pid_t spawn_writer(int fds[2]) {
    if (pipe(fds) != 0) { std::perror("pipe"); _exit(2); }
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        std::vector<char> buf(kBytes, 'x');
        size_t off = 0;
        while (off < buf.size()) {
            ssize_t w = write(fds[1], buf.data() + off, buf.size() - off);
            if (w < 0) { if (errno == EINTR) continue; _exit(1); }
            off += static_cast<size_t>(w);
        }
        close(fds[1]);
        _exit(0);
    }
    close(fds[1]);
    return pid;
}

static size_t drain(int fd) {
    size_t total = 0;
    char buf[8192];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) total += static_cast<size_t>(n);
        else if (n == 0) return total;
        else if (errno != EINTR) return total;
    }
}

int main() {
    alarm(30);
    int fds[2];
    pid_t pid = spawn_writer(fds);
    std::printf("pipe capacity: %d bytes, child wants to write %zu bytes\n", fcntl(fds[0], F_GETPIPE_SZ), kBytes);

    auto t0 = Clock::now();
    int status = 0;
    pid_t r = 0;
    while (ms_since(t0) < 2000 && (r = waitpid(pid, &status, WNOHANG)) == 0) usleep(10000);
    bool hung = (r == 0);
    std::printf("A. waiting for the child WITHOUT reading: %s after %ld ms\n",
                hung ? "child still running (blocked in write(), pipe is full)" : "child exited",
                ms_since(t0));
    size_t got = drain(fds[0]);
    waitpid(pid, &status, 0);
    close(fds[0]);
    std::printf("   after draining: %zu bytes read, child exit status %d\n", got, WEXITSTATUS(status));

    pid = spawn_writer(fds);
    auto t1 = Clock::now();
    size_t got2 = drain(fds[0]);
    waitpid(pid, &status, 0);
    close(fds[0]);
    std::printf("B. reading first, then waitpid: %zu bytes, child exit status %d, took %ld ms\n", got2,
                WEXITSTATUS(status), ms_since(t1));

    bool ok = hung && got == kBytes && got2 == kBytes && WEXITSTATUS(status) == 0;
    std::printf("RESULT: %s\n", ok ? "waitpid before draining deadlocks; draining first does not": "unexpected behaviour");
    return ok ? 0 : 1;
}
