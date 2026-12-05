#include "window_workers.hpp"

#include "processing.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

WorkerHooks g_worker_hooks;

namespace {

void close_fd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

struct Slot {
    pid_t pid = -1;
    int read_fd = -1;
    std::size_t window = 0;
};

[[noreturn]] void worker_main(std::size_t window_id, int result_fd, int own_read_fd,
                              const std::vector<int>& inherited_to_close,
                              const std::vector<Slot>& siblings,
                              const std::vector<double>& norm,
                              const std::vector<std::uint8_t>& mask, std::size_t W) {
    try {
        for (int fd : inherited_to_close) ::close(fd);
        for (const Slot& s : siblings) ::close(s.read_fd);
        ::close(own_read_fd);

        if (g_worker_hooks.in_worker) g_worker_hooks.in_worker(window_id, result_fd);

        WorkerResultMsg msg;
        msg.window_id = static_cast<std::uint32_t>(window_id);
        msg.values.resize(W);
        repair_window(norm.data() + window_id * W, mask.data() + window_id * W, W,
                      msg.values.data());
        bool ok = send_message(result_fd, MsgType::WorkerResult, encode_worker_result(msg));
        ::close(result_fd);
        ::_exit(ok ? 0 : 1);
    } catch (...) {
        ::_exit(1);
    }
}

bool read_worker_reply(const Slot& s, std::size_t W, double* dest, std::string& err) {
    const std::string who = "worker for window " + std::to_string(s.window);
    MsgType type{};
    std::vector<std::uint8_t> payload;
    IoStatus st = recv_message(s.read_fd, type, payload);
    if (st != IoStatus::Ok) {
        err = who + ": no valid reply (" + io_status_name(st) + ")";
        return false;
    }
    WorkerResultMsg r;
    if (type != MsgType::WorkerResult || !decode_worker_result(payload, r)) {
        err = who + ": invalid reply message";
        return false;
    }
    if (r.window_id != s.window || r.values.size() != W) {
        err = who + ": reply is for window " + std::to_string(r.window_id) + " with " +
              std::to_string(r.values.size()) + " values";
        return false;
    }
    MsgType t2{};
    std::vector<std::uint8_t> extra;
    if (recv_message(s.read_fd, t2, extra) != IoStatus::CleanEof) {
        err = who + ": unexpected data after the reply";
        return false;
    }
    std::copy(r.values.begin(), r.values.end(), dest);
    return true;
}

}  // namespace

bool process_windows(const std::vector<double>& norm, const std::vector<std::uint8_t>& mask,
                     std::size_t W, unsigned C, const std::vector<int>& fds_to_close_in_worker,
                     std::vector<double>& out, std::string& err) {
    const std::size_t K = norm.size() / W;
    out.assign(K * W, 0.0);
    if (K == 0) return true;
    if (mask.size() != norm.size()) {
        err = "mask length does not match the row length";
        return false;
    }

    std::size_t live = 0;
    for (std::size_t base = 0; base < K; base += C) {
        const std::size_t group_size = std::min<std::size_t>(C, K - base);
        std::vector<Slot> group;
        group.reserve(group_size);
        std::string group_err;

        for (std::size_t i = 0; i < group_size; ++i) {
            int fds[2];
            if (::pipe(fds) != 0) {
                group_err = std::string("pipe failed: ") + std::strerror(errno);
                break;
            }
            const std::size_t window = base + i;
            pid_t pid = ::fork();
            if (pid < 0) {
                group_err = "fork failed for window " + std::to_string(window) + ": " +
                            std::strerror(errno);
                ::close(fds[0]);
                ::close(fds[1]);
                break;
            }
            if (pid == 0) {
                worker_main(window, fds[1], fds[0], fds_to_close_in_worker, group, norm, mask, W);
            }
            ::close(fds[1]);
            Slot s;
            s.pid = pid;
            s.read_fd = fds[0];
            s.window = window;
            group.push_back(s);
            ++live;
            if (g_worker_hooks.on_fork) g_worker_hooks.on_fork(window, pid, live);
        }

        for (Slot& s : group) {
            std::string e;
            if (!read_worker_reply(s, W, out.data() + s.window * W, e) && group_err.empty())
                group_err = e;
            close_fd(s.read_fd);
        }

        for (Slot& s : group) {
            int status = 0;
            pid_t r;
            do {
                r = ::waitpid(s.pid, &status, 0);
            } while (r < 0 && errno == EINTR);
            if (r < 0) {
                if (group_err.empty())
                    group_err = std::string("waitpid failed: ") + std::strerror(errno);
                continue;
            }
            --live;
            if (g_worker_hooks.on_reap) g_worker_hooks.on_reap(s.pid, live);
            if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0) && group_err.empty()) {
                group_err = "worker for window " + std::to_string(s.window) +
                            (WIFSIGNALED(status)
                                 ? " was killed by signal " + std::to_string(WTERMSIG(status))
                                 : " exited with status " + std::to_string(WEXITSTATUS(status)));
            }
        }

        if (!group_err.empty()) {
            err = group_err;
            return false;
        }
    }
    return true;
}
