// Integration tests for Stage 2.
#include "protocol.hpp"
#include "stages.hpp"

#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

using Bytes = std::vector<std::uint8_t>;
struct Msg { MsgType type; Bytes payload; };
struct Result {
    int exit_code = -1;
    std::vector<Msg> msgs;
    IoStatus end_status = IoStatus::Ok;
    std::string err_text;
};

static Bytes frame(MsgType t, const Bytes& payload) {
    Bytes b(kHeaderSize);
    b[0] = static_cast<std::uint8_t>(t);
    std::uint32_t len = static_cast<std::uint32_t>(payload.size());
    std::memcpy(b.data() + 1, &len, 4);
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}
static Bytes array_msg(std::uint64_t seq, const std::vector<double>& v, const std::vector<std::uint8_t>& m) {
    ArrayMsg a; a.seq = seq; a.values = v; a.mask = m;
    return frame(MsgType::Array, encode_array(a));
}
static Bytes done_msg(std::uint64_t rows) { return frame(MsgType::Done, encode_done(rows)); }
static Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes r;
    for (const Bytes& p : parts) r.insert(r.end(), p.begin(), p.end());
    return r;
}

enum Mode { Normal, DownstreamClosed };

static Result run(const Bytes& input, Mode mode = Normal) {
    int in[2], out[2], ep[2];
    if (pipe(in) || pipe(out) || pipe(ep)) { perror("pipe"); exit(99); }
    pid_t stage = fork();
    if (stage == 0) {
        signal(SIGPIPE, SIG_IGN);
        close(in[1]); close(out[0]); close(ep[0]);
        dup2(ep[1], STDERR_FILENO); close(ep[1]);
        if (mode == DownstreamClosed) { /* out[1] is a pipe whose reader is gone */ }
        _exit(run_stage2(in[0], out[1]));
    }
    pid_t feeder = fork();
    if (feeder == 0) {
        signal(SIGPIPE, SIG_IGN);
        close(in[0]); close(out[0]); close(out[1]); close(ep[0]); close(ep[1]);
        bool ok = write_all(in[1], input.data(), input.size());
        close(in[1]);
        _exit(ok ? 0 : 1);
    }
    close(in[0]); close(in[1]); close(out[1]); close(ep[1]);

    Result r;
    if (mode == DownstreamClosed) {
        close(out[0]);                         // nobody reads Stage 2's output
    } else {
        for (;;) {
            Msg m;
            IoStatus s = recv_message(out[0], m.type, m.payload);
            if (s != IoStatus::Ok) { r.end_status = s; break; }
            r.msgs.push_back(std::move(m));
        }
        close(out[0]);
    }
    char buf[4096];
    ssize_t n;
    while ((n = read(ep[0], buf, sizeof buf)) > 0) r.err_text.append(buf, static_cast<size_t>(n));
    close(ep[0]);
    int st = 0;
    waitpid(stage, &st, 0);
    r.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
    waitpid(feeder, &st, 0);
    return r;
}

static bool as_array(const Msg& m, ArrayMsg& a) { return m.type == MsgType::Array && decode_array(m.payload, a); }
static bool is_done(const Msg& m, std::uint64_t rows) {
    std::uint64_t r = 0;
    return m.type == MsgType::Done && decode_done(m.payload, r) && r == rows;
}
static bool near(double a, double b) { return std::fabs(a - b) < 1e-12; }

static void test_normal() {
    Result r = run(cat({array_msg(0, {0, 5, 10}, {0, 0, 0}),
                        array_msg(1, {-10, 0, 10, 30}, {1, 0, 0, 1}),
                        done_msg(2)}));
    CHECK(r.exit_code == 0 && r.msgs.size() == 3 && r.end_status == IoStatus::CleanEof);
    ArrayMsg a;
    CHECK(r.msgs.size() == 3 && as_array(r.msgs[0], a) && a.seq == 0);
    CHECK(near(a.values[0], 0) && near(a.values[1], 0.5) && near(a.values[2], 1));
    CHECK(a.mask == (std::vector<std::uint8_t>{0, 0, 0}));
    CHECK(as_array(r.msgs[1], a) && a.seq == 1);
    CHECK(near(a.values[0], 0) && near(a.values[1], 0.25) && near(a.values[2], 0.5) && near(a.values[3], 1));
    CHECK(a.mask == (std::vector<std::uint8_t>{1, 0, 0, 1}));   // mask unchanged
    CHECK(is_done(r.msgs[2], 2));
    CHECK(r.err_text.empty());
}

static void test_constant_and_outlier_in_range() {
    Result r = run(cat({array_msg(0, {7, 7, 7, 7}, {0, 1, 0, 0}),
                        array_msg(1, {0, 1, 1000}, {0, 0, 1}),
                        done_msg(2)}));
    ArrayMsg a;
    CHECK(r.exit_code == 0 && r.msgs.size() == 3 && as_array(r.msgs[0], a));
    CHECK(a.values == (std::vector<double>{0, 0, 0, 0}));
    CHECK(a.mask == (std::vector<std::uint8_t>{0, 1, 0, 0}));
    CHECK(as_array(r.msgs[1], a));
    CHECK(near(a.values[0], 0) && near(a.values[1], 0.001) && near(a.values[2], 1));  // outlier used in max
}

static void test_empty_stream() {
    Result r = run(done_msg(0));
    CHECK(r.exit_code == 0 && r.msgs.size() == 1 && is_done(r.msgs[0], 0));
}

static void test_large_row() {
    std::vector<double> v(kMaxSamples);
    std::vector<std::uint8_t> m(kMaxSamples, 0);
    for (std::size_t i = 0; i < kMaxSamples; ++i) v[i] = static_cast<double>(i);
    m[0] = 1; m[kMaxSamples - 1] = 1;
    Result r = run(cat({array_msg(0, v, m), array_msg(1, v, m), done_msg(2)}));
    CHECK(r.exit_code == 0 && r.msgs.size() == 3);
    ArrayMsg a;
    CHECK(r.msgs.size() == 3 && as_array(r.msgs[1], a));
    CHECK(a.values.size() == kMaxSamples && a.mask == m);
    CHECK(near(a.values[0], 0) && near(a.values[kMaxSamples - 1], 1));
    CHECK(near(a.values[50000], 50000.0 / 99999.0));
}

static void check_error_out(const Result& r, const char* what) {
    CHECK(r.exit_code == 1);
    bool has_error = false, has_done = false;
    for (const Msg& m : r.msgs) { has_error = has_error || m.type == MsgType::Error; has_done = has_done || m.type == MsgType::Done; }
    if (!has_error) std::fprintf(stderr, "  (no ERROR message: %s)\n", what);
    CHECK(has_error);
    CHECK(!has_done);
}

static void test_error_forwarded() {
    ErrorMsg e; e.code = kErrBadInput; e.text = "line 7: invalid numeric token 'abc'";
    Result r = run(cat({array_msg(0, {1, 2}, {0, 0}), frame(MsgType::Error, encode_error(e))}));
    CHECK(r.exit_code == 1 && r.msgs.size() == 2);
    ErrorMsg got;
    CHECK(r.msgs.size() == 2 && r.msgs[1].type == MsgType::Error && decode_error(r.msgs[1].payload, got));
    CHECK(got.code == e.code && got.text == e.text);       // forwarded unchanged
    CHECK(r.err_text.empty());                             // not printed again
}

static void test_protocol_violations() {
    check_error_out(run(array_msg(0, {1, 2}, {0, 0})), "EOF without DONE");
    check_error_out(run(Bytes{}), "empty stream");
    check_error_out(run(cat({array_msg(0, {1, 2}, {0, 0}), array_msg(2, {1, 2}, {0, 0}), done_msg(2)})), "sequence gap");
    check_error_out(run(cat({array_msg(1, {1, 2}, {0, 0}), done_msg(1)})), "does not start at 0");
    check_error_out(run(cat({array_msg(0, {1, 2}, {0, 0}), done_msg(5)})), "DONE count mismatch");
    check_error_out(run(cat({array_msg(0, {1, 2}, {0, 0}), done_msg(1), array_msg(1, {1}, {0})})), "data after DONE");
    check_error_out(run(cat({done_msg(0), done_msg(0)})), "second DONE");
    check_error_out(run(frame(MsgType::Path, encode_path("x.txt"))), "wrong type");
    check_error_out(run(frame(MsgType::RowResult, encode_row_result(RowResultMsg{}))), "wrong type 2");
    {   // truncated message: header announces 100 bytes, only 10 arrive
        Bytes b(kHeaderSize + 10, 0);
        b[0] = static_cast<std::uint8_t>(MsgType::Array);
        std::uint32_t len = 100; std::memcpy(b.data() + 1, &len, 4);
        check_error_out(run(b), "truncated");
    }
    {   // unknown message type
        Bytes b = {99, 0, 0, 0, 0};
        check_error_out(run(b), "bad type");
    }
    {   // absurd length
        Bytes b = {static_cast<std::uint8_t>(MsgType::Array), 0xFF, 0xFF, 0xFF, 0xFF};
        check_error_out(run(b), "bad length");
    }
    {   // well-framed ARRAY whose mask contains a 2
        ArrayMsg a; a.seq = 0; a.values = {1, 2}; a.mask = {0, 2};
        check_error_out(run(frame(MsgType::Array, encode_array(a))), "bad mask byte");
    }
    {   // well-framed ARRAY whose declared count does not fit the payload
        Bytes p = encode_array(ArrayMsg{0, {1, 2}, {0, 0}});
        p.pop_back();
        check_error_out(run(frame(MsgType::Array, p)), "short payload");
    }
}

static void test_downstream_closed() {
    std::vector<double> v(20000, 1.0);
    v[1] = 2.0;
    std::vector<std::uint8_t> m(20000, 0);
    Result r = run(cat({array_msg(0, v, m), array_msg(1, v, m), done_msg(2)}), DownstreamClosed);
    CHECK(r.exit_code == 1);   // EPIPE -> failure, not a crash (exit code would be >= 1000)
}

int main() {
    alarm(100);
    signal(SIGPIPE, SIG_IGN);
    test_normal();
    test_constant_and_outlier_in_range();
    test_empty_stream();
    test_large_row();
    test_error_forwarded();
    test_protocol_violations();
    test_downstream_closed();
    if (failures == 0) std::puts("stage2 tests: ok");
    else std::fprintf(stderr, "stage2 tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
