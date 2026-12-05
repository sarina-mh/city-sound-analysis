#include "pipeline.hpp"

#include "protocol.hpp"
#include "stages.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

struct Pipe {
    int r = -1;
    int w = -1;
};

void close_fd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}
void close_pipe(Pipe& p) {
    close_fd(p.r);
    close_fd(p.w);
}
bool make_pipe(Pipe& p) {
    int fds[2];
    if (::pipe(fds) != 0) return false;
    p.r = fds[0];
    p.w = fds[1];
    return true;
}

void print_error(const std::string& text) { std::cerr << "error: " << text << "\n"; }

//   path : main    --path-->      Stage 1
//   p12  : Stage 1 --array+mask-> Stage 2
//   p23  : Stage 2 --normalized-> Stage 3
//   out  : Stage 3 --row results-> main
struct Pipes {
    Pipe path, p12, p23, out;
};

[[noreturn]] void run_child(int stage, Pipes& p, std::size_t window_size, unsigned worker_limit) {
    int keep_a = -1, keep_b = -1;
    switch (stage) {
        case 1: keep_a = p.path.r; keep_b = p.p12.w; break;
        case 2: keep_a = p.p12.r;  keep_b = p.p23.w; break;
        default: keep_a = p.p23.r; keep_b = p.out.w; break;
    }
    int* all[8] = {&p.path.r, &p.path.w, &p.p12.r, &p.p12.w,
                   &p.p23.r,  &p.p23.w,  &p.out.r, &p.out.w};
    for (int* fd : all)
        if (*fd != keep_a && *fd != keep_b) close_fd(*fd);

    int rc = 1;
    try {
        if (stage == 1) rc = run_stage1(keep_a, keep_b);
        else if (stage == 2) rc = run_stage2(keep_a, keep_b);
        else rc = run_stage3(keep_a, keep_b, window_size, worker_limit);
    } catch (const std::exception& e) {
        std::cerr << "error: stage " << stage << ": unexpected failure: " << e.what() << "\n";
        rc = 1;
    } catch (...) {
        rc = 1;
    }
    _exit(rc == 0 ? 0 : 1);
}

class OutputFile {
public:
    bool open_temp() {
        tmp_path_ = ".output.txt.tmp." + std::to_string(static_cast<long>(::getpid()));
        fd_ = ::open(tmp_path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd_ < 0) {
            print_error("cannot create temporary output file '" + tmp_path_ +
                        "': " + std::strerror(errno));
            return false;
        }
        return true;
    }

    // ROW <seq> <chunk_count>, then CHUNK <id> <v1> ... <vW> per window.
    bool write_row(std::uint64_t seq, std::uint32_t chunks, const std::vector<double>& v,
                   std::size_t W) {
        buf_ += "ROW " + std::to_string(seq) + " " + std::to_string(chunks) + "\n";
        for (std::uint32_t c = 0; c < chunks; ++c) {
            buf_ += "CHUNK " + std::to_string(c);
            for (std::size_t i = 0; i < W; ++i) {
                char num[64];
                std::snprintf(num, sizeof num, " %.6f", v[static_cast<std::size_t>(c) * W + i]);
                buf_ += num;
            }
            buf_ += "\n";
            if (buf_.size() >= (1u << 20) && !flush()) return false;
        }
        return buf_.size() < (1u << 20) || flush();
    }

    bool publish() {
        if (!flush()) return false;
        int fd = fd_;
        fd_ = -1;
        if (::close(fd) != 0) {
            print_error("cannot finish output file: " + std::string(std::strerror(errno)));
            discard();
            return false;
        }
        if (::rename(tmp_path_.c_str(), "output.txt") != 0) {
            print_error("cannot rename output file to output.txt: " +
                        std::string(std::strerror(errno)));
            discard();
            return false;
        }
        tmp_path_.clear();
        return true;
    }

    void discard() {
        close_fd(fd_);
        if (!tmp_path_.empty()) {
            ::unlink(tmp_path_.c_str());
            tmp_path_.clear();
        }
    }

    ~OutputFile() { discard(); }

private:
    bool flush() {
        if (!buf_.empty() && !write_all(fd_, buf_.data(), buf_.size())) {
            print_error("cannot write output file: " + std::string(std::strerror(errno)));
            return false;
        }
        buf_.clear();
        return true;
    }

    int fd_ = -1;
    std::string tmp_path_;
    std::string buf_;
};

bool collect_results(int fd, std::size_t W, OutputFile& out) {
    std::uint64_t expected_seq = 0;
    for (;;) {
        MsgType type{};
        std::vector<std::uint8_t> payload;
        IoStatus st = recv_message(fd, type, payload);
        if (st != IoStatus::Ok) {
            print_error(std::string("result stream ended without a valid DONE (") +
                        io_status_name(st) + ")");
            return false;
        }
        if (type == MsgType::RowResult) {
            RowResultMsg r;
            if (!decode_row_result(payload, r)) {
                print_error("invalid ROW_RESULT message");
                return false;
            }
            if (r.seq != expected_seq) {
                print_error("result for row " + std::to_string(r.seq) + " arrived but row " +
                            std::to_string(expected_seq) + " was expected");
                return false;
            }
            if (static_cast<std::uint64_t>(r.chunk_count) * W != r.values.size()) {
                print_error("row " + std::to_string(r.seq) + ": value count does not match chunk count");
                return false;
            }
            if (!out.write_row(r.seq, r.chunk_count, r.values, W)) return false;
            ++expected_seq;
        } else if (type == MsgType::Done) {
            std::uint64_t rows = 0;
            if (!decode_done(payload, rows) || rows != expected_seq) {
                print_error("DONE row count does not match the rows received");
                return false;
            }
            MsgType t2{};
            std::vector<std::uint8_t> extra;
            if (recv_message(fd, t2, extra) != IoStatus::CleanEof) {
                print_error("unexpected data after DONE");
                return false;
            }
            return true;
        } else if (type == MsgType::Error) {
            ErrorMsg e;
            if (!decode_error(payload, e)) print_error("invalid ERROR message");
            return false;
        } else {
            print_error("unexpected message type " + std::to_string(static_cast<int>(type)));
            return false;
        }
    }
}

bool reap_children(const pid_t pids[3]) {
    bool all_ok = true;
    for (int i = 0; i < 3; ++i) {
        if (pids[i] <= 0) continue;
        int status = 0;
        pid_t r;
        do {
            r = ::waitpid(pids[i], &status, 0);
        } while (r < 0 && errno == EINTR);
        if (r < 0) {
            print_error("waitpid failed for stage " + std::to_string(i + 1) + ": " +
                        std::strerror(errno));
            all_ok = false;
        } else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        } else {
            all_ok = false;
            if (WIFSIGNALED(status))
                print_error("stage " + std::to_string(i + 1) + " was killed by signal " +
                            std::to_string(WTERMSIG(status)));
        }
    }
    return all_ok;
}

}

int run_pipeline(const std::string& input_path, std::size_t window_size, unsigned worker_limit) {
    if (input_path.empty() || input_path.size() > kMaxPathLen) {
        print_error("input path must be between 1 and " + std::to_string(kMaxPathLen) + " bytes");
        return 1;
    }

    Pipes p;
    if (!make_pipe(p.path) || !make_pipe(p.p12) || !make_pipe(p.p23) || !make_pipe(p.out)) {
        print_error(std::string("pipe failed: ") + std::strerror(errno));
        close_pipe(p.path); close_pipe(p.p12); close_pipe(p.p23); close_pipe(p.out);
        return 1;
    }

    pid_t pids[3] = {-1, -1, -1};
    bool ok = true;
    for (int stage = 1; stage <= 3 && ok; ++stage) {
        pid_t pid = ::fork();
        if (pid < 0) {
            print_error(std::string("fork failed for stage ") + std::to_string(stage) + ": " +
                        std::strerror(errno));
            ok = false;
        } else if (pid == 0) {
            run_child(stage, p, window_size, worker_limit);
        } else {
            pids[stage - 1] = pid;
        }
    }

    close_fd(p.path.r);
    close_pipe(p.p12);
    close_pipe(p.p23);
    close_fd(p.out.w);

    OutputFile out;
    if (ok) ok = out.open_temp();

    if (ok && !send_message(p.path.w, MsgType::Path, encode_path(input_path))) {
        print_error(std::string("cannot send the input path to stage 1: ") + std::strerror(errno));
        ok = false;
    }
    close_fd(p.path.w);

    if (ok) ok = collect_results(p.out.r, window_size, out);
    close_fd(p.out.r);

    bool children_ok = reap_children(pids);
    ok = ok && children_ok;

    if (ok) ok = out.publish();
    else out.discard();
    return ok ? 0 : 1;
}
