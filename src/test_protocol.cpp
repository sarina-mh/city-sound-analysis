// Unit tests for the protocol layer. Uses real pipes and fork().
// Build: make tests/test_protocol      Run: ./tests/test_protocol
#include "protocol.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

struct Pipe {
    int r = -1, w = -1;
    Pipe() { int fds[2]; if (pipe(fds) != 0) { perror("pipe"); _exit(99); } r = fds[0]; w = fds[1]; }
};

static void reap(pid_t pid, int expect_status = 0) {
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == expect_status);
}

// 1. plain round trip inside one process
static void test_roundtrip_small() {
    Pipe p;
    char out[100], in[100];
    for (int i = 0; i < 100; ++i) out[i] = static_cast<char>(i);
    CHECK(write_all(p.w, out, sizeof out));
    CHECK(read_all(p.r, in, sizeof in) == IoStatus::Ok);
    CHECK(std::memcmp(out, in, sizeof out) == 0);
    CHECK(read_all(p.r, in, 0) == IoStatus::Ok);  // n == 0
    close(p.r); close(p.w);
}

// 2. message much bigger than the 64 KB pipe buffer (needs a concurrent reader)
static void test_large_message() {
    Pipe p;
    ArrayMsg a;
    a.seq = 7;
    a.values.resize(kMaxSamples);
    a.mask.resize(kMaxSamples);
    for (std::size_t i = 0; i < kMaxSamples; ++i) {
        a.values[i] = static_cast<double>(i) * 0.5 - 1000.0;
        a.mask[i] = (i % 3 == 0) ? 1 : 0;
    }
    pid_t pid = fork();
    if (pid == 0) {
        close(p.r);
        bool ok = send_message(p.w, MsgType::Array, encode_array(a));
        close(p.w);
        _exit(ok ? 0 : 1);
    }
    close(p.w);
    MsgType t{};
    std::vector<std::uint8_t> payload;
    CHECK(recv_message(p.r, t, payload) == IoStatus::Ok);
    CHECK(t == MsgType::Array);
    CHECK(payload.size() > 65536);
    ArrayMsg b;
    CHECK(decode_array(payload, b));
    CHECK(b.seq == 7 && b.values == a.values && b.mask == a.mask);
    // after the message the writer closed: clean EOF
    CHECK(recv_message(p.r, t, payload) == IoStatus::CleanEof);
    close(p.r);
    reap(pid);
}

// 3. data arrives one byte at a time (read() returns partial data)
static void test_dribbled_bytes() {
    Pipe p;
    std::vector<std::uint8_t> pl = encode_path("some/dir/input.txt");
    pid_t pid = fork();
    if (pid == 0) {
        close(p.r);
        std::uint8_t header[kHeaderSize];
        header[0] = static_cast<std::uint8_t>(MsgType::Path);
        std::uint32_t len = static_cast<std::uint32_t>(pl.size());
        std::memcpy(header + 1, &len, 4);
        for (std::uint8_t b : header) { if (write(p.w, &b, 1) != 1) _exit(1); usleep(500); }
        for (std::uint8_t b : pl) { if (write(p.w, &b, 1) != 1) _exit(1); usleep(500); }
        close(p.w);
        _exit(0);
    }
    close(p.w);
    MsgType t{};
    std::vector<std::uint8_t> payload;
    CHECK(recv_message(p.r, t, payload) == IoStatus::Ok);
    std::string path;
    CHECK(t == MsgType::Path && decode_path(payload, path) && path == "some/dir/input.txt");
    close(p.r);
    reap(pid);
}

// 4. EOF handling: clean, truncated header, truncated payload
static void test_eof_cases() {
    MsgType t{};
    std::vector<std::uint8_t> payload;
    {   // nothing sent
        Pipe p; close(p.w);
        CHECK(recv_message(p.r, t, payload) == IoStatus::CleanEof);
        close(p.r);
    }
    {   // 2 bytes of a 5-byte header
        Pipe p;
        std::uint8_t two[2] = {static_cast<std::uint8_t>(MsgType::Done), 8};
        CHECK(write_all(p.w, two, 2)); close(p.w);
        CHECK(recv_message(p.r, t, payload) == IoStatus::Truncated);
        close(p.r);
    }
    {   // full header announcing 100 bytes, only 10 delivered
        Pipe p;
        std::uint8_t h[kHeaderSize] = {static_cast<std::uint8_t>(MsgType::Array)};
        std::uint32_t len = 100; std::memcpy(h + 1, &len, 4);
        std::uint8_t body[10] = {0};
        CHECK(write_all(p.w, h, kHeaderSize) && write_all(p.w, body, 10)); close(p.w);
        CHECK(recv_message(p.r, t, payload) == IoStatus::Truncated);
        close(p.r);
    }
    {   // full header announcing 100 bytes, zero delivered
        Pipe p;
        std::uint8_t h[kHeaderSize] = {static_cast<std::uint8_t>(MsgType::Array)};
        std::uint32_t len = 100; std::memcpy(h + 1, &len, 4);
        CHECK(write_all(p.w, h, kHeaderSize)); close(p.w);
        CHECK(recv_message(p.r, t, payload) == IoStatus::Truncated);
        close(p.r);
    }
}

// 5. invalid header: absurd length, unknown type
static void test_bad_header() {
    MsgType t{};
    std::vector<std::uint8_t> payload;
    for (std::uint32_t len : {kMaxPayload + 1, 0xFFFFFFFFu}) {
        Pipe p;
        std::uint8_t h[kHeaderSize] = {static_cast<std::uint8_t>(MsgType::Array)};
        std::memcpy(h + 1, &len, 4);
        CHECK(write_all(p.w, h, kHeaderSize));
        CHECK(recv_message(p.r, t, payload) == IoStatus::BadLength);
        close(p.r); close(p.w);
    }
    for (std::uint8_t bad : {std::uint8_t(0), std::uint8_t(7), std::uint8_t(99), std::uint8_t(255)}) {
        Pipe p;
        std::uint8_t h[kHeaderSize] = {bad, 0, 0, 0, 0};
        CHECK(write_all(p.w, h, kHeaderSize));
        CHECK(recv_message(p.r, t, payload) == IoStatus::BadType);
        close(p.r); close(p.w);
    }
    {   // max allowed length is accepted at the header level (and then truncated)
        Pipe p;
        std::uint8_t h[kHeaderSize] = {static_cast<std::uint8_t>(MsgType::Array)};
        std::uint32_t len = kMaxPayload; std::memcpy(h + 1, &len, 4);
        CHECK(write_all(p.w, h, kHeaderSize)); close(p.w);
        CHECK(recv_message(p.r, t, payload) == IoStatus::Truncated);
        close(p.r);
    }
    {   // zero-length payload is a legal message
        Pipe p;
        CHECK(send_message(p.w, MsgType::Done, {}));
        CHECK(recv_message(p.r, t, payload) == IoStatus::Ok && payload.empty());
        close(p.r); close(p.w);
    }
}

// 6. writing to a pipe whose reader is gone gives EPIPE, not a crash
static void test_epipe() {
    signal(SIGPIPE, SIG_IGN);
    Pipe p;
    close(p.r);
    char b[16] = {0};
    errno = 0;
    CHECK(!write_all(p.w, b, sizeof b));
    CHECK(errno == EPIPE);
    CHECK(!send_message(p.w, MsgType::Done, encode_done(1)));
    close(p.w);
    // oversized payload refused before any write
    Pipe q;
    std::vector<std::uint8_t> big(kMaxPayload + 1);
    CHECK(!send_message(q.w, MsgType::Array, big));
    close(q.r); close(q.w);
}

// 7. read() interrupted by a signal (EINTR) is retried transparently
static volatile sig_atomic_t alarm_seen = 0;
static void on_alarm(int) { alarm_seen = 1; }
static void test_eintr() {
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // no SA_RESTART: read() really returns EINTR
    sigaction(SIGALRM, &sa, nullptr);

    Pipe p;
    pid_t pid = fork();
    if (pid == 0) {
        close(p.r);
        usleep(300000);  // reader will be blocked and interrupted meanwhile
        const char msg[4] = {'a', 'b', 'c', 'd'};
        bool ok = write_all(p.w, msg, 4);
        close(p.w);
        _exit(ok ? 0 : 1);
    }
    close(p.w);
    struct itimerval tv;
    std::memset(&tv, 0, sizeof tv);
    tv.it_value.tv_usec = 50000;
    setitimer(ITIMER_REAL, &tv, nullptr);
    char in[4];
    CHECK(read_all(p.r, in, 4) == IoStatus::Ok);
    CHECK(alarm_seen == 1);
    CHECK(std::memcmp(in, "abcd", 4) == 0);
    close(p.r);
    reap(pid);
    signal(SIGALRM, SIG_DFL);
}

// 8. encode/decode round trips and rejection of malformed payloads
static void test_codecs() {
    {   // PATH
        std::string s;
        CHECK(decode_path(encode_path("a.txt"), s) && s == "a.txt");
        CHECK(!decode_path(encode_path(""), s));
        CHECK(!decode_path(encode_path(std::string(kMaxPathLen + 1, 'x')), s));
        auto bad = encode_path("abc"); bad.pop_back();
        CHECK(!decode_path(bad, s));
        bad = encode_path("abc"); bad.push_back(0);
        CHECK(!decode_path(bad, s));
        CHECK(!decode_path({}, s));
    }
    {   // ARRAY
        ArrayMsg a, b;
        a.seq = 123456789012ULL;
        a.values = {1.5, -2.25, 1e100, 0.0, -0.0};
        a.mask = {0, 1, 0, 1, 0};
        CHECK(decode_array(encode_array(a), b));
        CHECK(b.seq == a.seq && b.values == a.values && b.mask == a.mask);
        auto bad = encode_array(a); bad.pop_back();
        CHECK(!decode_array(bad, b));
        bad = encode_array(a); bad.push_back(0);
        CHECK(!decode_array(bad, b));
        bad = encode_array(a); bad.back() = 2;  // mask byte must be 0/1
        CHECK(!decode_array(bad, b));
        ArrayMsg empty; empty.seq = 1;
        CHECK(!decode_array(encode_array(empty), b));  // n == 0 is invalid
        ArrayMsg huge; huge.values.assign(kMaxSamples + 1, 0.0); huge.mask.assign(kMaxSamples + 1, 0);
        CHECK(!decode_array(encode_array(huge), b));
        CHECK(!decode_array({}, b));
    }
    {   // WORKER_RESULT
        WorkerResultMsg a, b;
        a.window_id = 3; a.values = {0.1, 0.2, 0.3};
        CHECK(decode_worker_result(encode_worker_result(a), b));
        CHECK(b.window_id == 3 && b.values == a.values);
        auto bad = encode_worker_result(a); bad.pop_back();
        CHECK(!decode_worker_result(bad, b));
        WorkerResultMsg e; e.window_id = 1;
        CHECK(!decode_worker_result(encode_worker_result(e), b));
    }
    {   // ROW_RESULT
        RowResultMsg a, b;
        a.seq = 9; a.chunk_count = 2; a.values = {0, 0.5, 1, 0.25};
        CHECK(decode_row_result(encode_row_result(a), b));
        CHECK(b.seq == 9 && b.chunk_count == 2 && b.values == a.values);
        RowResultMsg zero; zero.seq = 4;  // K == 0: no values
        CHECK(decode_row_result(encode_row_result(zero), b));
        CHECK(b.seq == 4 && b.chunk_count == 0 && b.values.empty());
        auto bad = encode_row_result(a); bad.pop_back();
        CHECK(!decode_row_result(bad, b));
    }
    {   // DONE
        std::uint64_t rows = 0;
        CHECK(decode_done(encode_done(11), rows) && rows == 11);
        auto bad = encode_done(11); bad.push_back(0);
        CHECK(!decode_done(bad, rows));
        CHECK(!decode_done({}, rows));
    }
    {   // ERROR
        ErrorMsg a, b;
        a.code = 5; a.text = "line 12: bad token";
        CHECK(decode_error(encode_error(a), b) && b.code == 5 && b.text == a.text);
        a.text = std::string(5000, 'x');  // long text is truncated, still valid
        CHECK(decode_error(encode_error(a), b) && b.text.size() == kMaxErrorText);
        auto bad = encode_error(b); bad.pop_back();
        CHECK(!decode_error(bad, b));
    }
}

int main() {
    alarm(40);  // safety net against hangs
    test_roundtrip_small();
    test_large_message();
    test_dribbled_bytes();
    test_eof_cases();
    test_bad_header();
    test_epipe();
    test_eintr();
    test_codecs();
    if (failures == 0) std::puts("protocol tests: ok");
    else std::fprintf(stderr, "protocol tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
