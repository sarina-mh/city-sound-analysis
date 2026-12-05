#include "stages.hpp"

#include "input_parse.hpp"
#include "processing.hpp"
#include "protocol.hpp"
#include "window_workers.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
void report_error(int out_fd, std::uint32_t code, const std::string& text) {
    std::cerr << "error: " << text << "\n";
    ErrorMsg e;
    e.code = code;
    e.text = text;
    send_message(out_fd, MsgType::Error, encode_error(e));  // best effort
}

struct FdGuard {
    int fd;
    ~FdGuard() { if (fd >= 0) ::close(fd); }
};

constexpr std::size_t kMaxLineBytes = 32u << 20;  // 32 MiB: far above any valid row

int stage1_body(int path_read_fd, int to_stage2_fd) {
    // 1. receive the file path (the only thing Stage 1 gets from main)
    MsgType type{};
    std::vector<std::uint8_t> payload;
    IoStatus st = recv_message(path_read_fd, type, payload);
    if (st != IoStatus::Ok) {
        report_error(to_stage2_fd, kErrProtocol,
                     std::string("stage 1: cannot receive path: ") + io_status_name(st));
        return 1;
    }
    std::string path;
    if (type != MsgType::Path || !decode_path(payload, path)) {
        report_error(to_stage2_fd, kErrProtocol, "stage 1: invalid path message");
        return 1;
    }

    FdGuard file{::open(path.c_str(), O_RDONLY)};
    if (file.fd < 0) {
        report_error(to_stage2_fd, kErrIo,
                     "cannot open '" + path + "': " + std::strerror(errno));
        return 1;
    }

    LineReader reader(file.fd, kMaxLineBytes);
    std::string line, err;
    std::vector<double> values;
    std::uint64_t line_no = 0;
    std::uint64_t seq = 0;
    for (;;) {
        LineReader::Status rs = reader.next(line);
        if (rs == LineReader::Status::Eof) break;
        ++line_no;
        if (rs == LineReader::Status::TooLong) {
            report_error(to_stage2_fd, kErrBadInput,
                         "line " + std::to_string(line_no) + ": line is too long");
            return 1;
        }
        if (rs == LineReader::Status::IoError) {
            report_error(to_stage2_fd, kErrIo,
                         "read error near line " + std::to_string(line_no) + ": " +
                             std::strerror(reader.last_errno()));
            return 1;
        }
        if (is_blank_line(line)) continue;

        if (!parse_line(line, values, err)) {
            report_error(to_stage2_fd, kErrBadInput,
                         "line " + std::to_string(line_no) + ": " + err);
            return 1;
        }
        ArrayMsg msg;
        msg.seq = seq++;
        msg.mask = detect_outliers(values);
        msg.values = std::move(values);
        if (!send_message(to_stage2_fd, MsgType::Array, encode_array(msg))) {
            std::cerr << "error: stage 1: cannot send row " << msg.seq << " to stage 2: "
                      << std::strerror(errno) << "\n";
            return 1;
        }
    }

    if (!send_message(to_stage2_fd, MsgType::Done, encode_done(seq))) {
        std::cerr << "error: stage 1: cannot send DONE: " << std::strerror(errno) << "\n";
        return 1;
    }
    return 0;
}

}

int run_stage1(int path_read_fd, int to_stage2_fd) {
    int rc = stage1_body(path_read_fd, to_stage2_fd);
    ::close(path_read_fd);
    ::close(to_stage2_fd);
    return rc;
}

namespace {
int pump_stage(const char* name, int in_fd, int out_fd,
               const std::function<bool(ArrayMsg&)>& handle) {
    std::uint64_t expected_seq = 0;
    for (;;) {
        MsgType type{};
        std::vector<std::uint8_t> payload;
        IoStatus st = recv_message(in_fd, type, payload);
        if (st != IoStatus::Ok) {
            report_error(out_fd, kErrProtocol,
                         std::string(name) + ": input ended unexpectedly (" +
                             io_status_name(st) + ")");
            return 1;
        }
        switch (type) {
            case MsgType::Array: {
                ArrayMsg a;
                if (!decode_array(payload, a)) {
                    report_error(out_fd, kErrProtocol, std::string(name) + ": invalid ARRAY message");
                    return 1;
                }
                if (a.seq != expected_seq) {
                    report_error(out_fd, kErrProtocol,
                                 std::string(name) + ": expected row " + std::to_string(expected_seq) +
                                     " but got row " + std::to_string(a.seq));
                    return 1;
                }
                if (!handle(a)) return 1;
                ++expected_seq;
                break;
            }
            case MsgType::Done: {
                std::uint64_t rows = 0;
                if (!decode_done(payload, rows) || rows != expected_seq) {
                    report_error(out_fd, kErrProtocol,
                                 std::string(name) + ": DONE count does not match the rows received");
                    return 1;
                }
                MsgType t2{};
                std::vector<std::uint8_t> extra;
                IoStatus st2 = recv_message(in_fd, t2, extra);
                if (st2 != IoStatus::CleanEof) {
                    report_error(out_fd, kErrProtocol,
                                 std::string(name) + ": unexpected data after DONE");
                    return 1;
                }
                if (!send_message(out_fd, MsgType::Done, encode_done(rows))) {
                    std::cerr << "error: " << name << ": cannot send DONE: "
                              << std::strerror(errno) << "\n";
                    return 1;
                }
                return 0;
            }
            case MsgType::Error: {
                ErrorMsg e;
                if (!decode_error(payload, e)) {
                    report_error(out_fd, kErrProtocol, std::string(name) + ": invalid ERROR message");
                } else {
                    send_message(out_fd, MsgType::Error, payload);
                }
                return 1;
            }
            default:
                report_error(out_fd, kErrProtocol,
                             std::string(name) + ": unexpected message type " +
                                 std::to_string(static_cast<int>(type)));
                return 1;
        }
    }
}

int stage2_body(int from_stage1_fd, int to_stage3_fd) {
    return pump_stage("stage 2", from_stage1_fd, to_stage3_fd, [&](ArrayMsg& a) {
        std::vector<double> y;
        std::string err;
        if (!normalize_minmax(a.values, y, err)) {
            report_error(to_stage3_fd, kErrInternal,
                         "stage 2: row " + std::to_string(a.seq) + ": " + err);
            return false;
        }
        ArrayMsg out;
        out.seq = a.seq;
        out.values = std::move(y);
        out.mask = std::move(a.mask);
        if (!send_message(to_stage3_fd, MsgType::Array, encode_array(out))) {
            std::cerr << "error: stage 2: cannot send row " << out.seq << " to stage 3: "
                      << std::strerror(errno) << "\n";
            return false;
        }
        return true;
    });
}

int stage3_body(int from_stage2_fd, int to_main_fd, std::size_t window_size,
                unsigned worker_limit) {
    return pump_stage("stage 3", from_stage2_fd, to_main_fd, [&](ArrayMsg& a) {
        RowResultMsg r;
        r.seq = a.seq;
        r.chunk_count = static_cast<std::uint32_t>(a.values.size() / window_size);
        if (r.chunk_count > 0) {
            std::string err;
            if (!process_windows(a.values, a.mask, window_size, worker_limit,
                                 {from_stage2_fd, to_main_fd}, r.values, err)) {
                report_error(to_main_fd, kErrInternal,
                             "stage 3: row " + std::to_string(a.seq) + ": " + err);
                return false;
            }
        }
        if (!send_message(to_main_fd, MsgType::RowResult, encode_row_result(r))) {
            std::cerr << "error: stage 3: cannot send result for row " << a.seq << ": "
                      << std::strerror(errno) << "\n";
            return false;
        }
        return true;
    });
}

}

int run_stage2(int from_stage1_fd, int to_stage3_fd) {
    int rc = stage2_body(from_stage1_fd, to_stage3_fd);
    ::close(from_stage1_fd);
    ::close(to_stage3_fd);
    return rc;
}

int run_stage3(int from_stage2_fd, int to_main_fd,
               std::size_t window_size, unsigned worker_limit) {
    int rc = stage3_body(from_stage2_fd, to_main_fd, window_size, worker_limit);
    ::close(from_stage2_fd);
    ::close(to_main_fd);
    return rc;
}
