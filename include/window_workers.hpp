#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

struct WorkerHooks {
    void (*on_fork)(std::size_t window_id, pid_t pid, std::size_t live) = nullptr;
    void (*on_reap)(pid_t pid, std::size_t live) = nullptr;
    void (*in_worker)(std::size_t window_id, int result_fd) = nullptr;
};
extern WorkerHooks g_worker_hooks;

// Repairs every full window of one normalized row with worker processes.
bool process_windows(const std::vector<double>& norm, const std::vector<std::uint8_t>& mask, std::size_t window_size,
     unsigned worker_limit, const std::vector<int>& fds_to_close_in_worker, std::vector<double>& out, std::string& err);
