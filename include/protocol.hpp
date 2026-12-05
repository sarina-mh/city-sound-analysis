#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

//format of every message [type: 1 byte][payload_len: 4 bytes][payload: payload_len bytes]
enum class MsgType : std::uint8_t {
    Path = 1,          // main -> stage 1
    Array = 2,         // stage 1 -> stage 2 -> stage 3
    WorkerResult = 3,  // worker -> stage 3
    RowResult = 4,     // stage 3 -> main
    Done = 5,          // successful end of stream
    Error = 6          // failure report
};

enum class IoStatus {
    Ok,         // everything was transferred
    CleanEof,   // peer closed the pipe before the first byte of a message
    Truncated,  // peer closed the pipe in the middle of a message
    IoError,    // read()/write() failed (errno is set)
    BadLength,  // header announced a payload larger than kMaxPayload
    BadType     // header contains an unknown message type
};

constexpr std::size_t kHeaderSize = 5;
constexpr std::uint32_t kMaxPayload = 1u << 20;
constexpr std::size_t kMaxSamples = 100000;
constexpr std::size_t kMaxPathLen = 4096;
constexpr std::size_t kMaxErrorText = 512;

constexpr std::uint32_t kErrBadInput = 1;
constexpr std::uint32_t kErrIo = 2;
constexpr std::uint32_t kErrProtocol = 3;
constexpr std::uint32_t kErrInternal = 4;

const char* io_status_name(IoStatus s);

IoStatus read_all(int fd, void* buf, std::size_t n);
bool write_all(int fd, const void* buf, std::size_t n);

bool send_message(int fd, MsgType type, const std::vector<std::uint8_t>& payload);
IoStatus recv_message(int fd, MsgType& type, std::vector<std::uint8_t>& payload);

// PATH: [len u32][bytes]
std::vector<std::uint8_t> encode_path(const std::string& path);
bool decode_path(const std::vector<std::uint8_t>& payload, std::string& path);

// ARRAY: [seq u64][n u32][n doubles][n mask bytes]
struct ArrayMsg {
    std::uint64_t seq = 0;
    std::vector<double> values;
    std::vector<std::uint8_t> mask;  // 0 = healthy, 1 = outlier; same length as values
};
std::vector<std::uint8_t> encode_array(const ArrayMsg& m);
bool decode_array(const std::vector<std::uint8_t>& payload, ArrayMsg& m);

// WORKER_RESULT: [window_id u32][count u32][count doubles]
struct WorkerResultMsg {
    std::uint32_t window_id = 0;
    std::vector<double> values;
};
std::vector<std::uint8_t> encode_worker_result(const WorkerResultMsg& m);
bool decode_worker_result(const std::vector<std::uint8_t>& payload, WorkerResultMsg& m);

// ROW_RESULT: [seq u64][chunk_count u32][value_count u32][value_count doubles]
struct RowResultMsg {
    std::uint64_t seq = 0;
    std::uint32_t chunk_count = 0;
    std::vector<double> values;
};
std::vector<std::uint8_t> encode_row_result(const RowResultMsg& m);
bool decode_row_result(const std::vector<std::uint8_t>& payload, RowResultMsg& m);

// DONE: [rows u64]
std::vector<std::uint8_t> encode_done(std::uint64_t rows);
bool decode_done(const std::vector<std::uint8_t>& payload, std::uint64_t& rows);

// ERROR: [code u32][len u32][text bytes]
struct ErrorMsg {
    std::uint32_t code = 0;
    std::string text;
};
std::vector<std::uint8_t> encode_error(const ErrorMsg& m);
bool decode_error(const std::vector<std::uint8_t>& payload, ErrorMsg& m);
