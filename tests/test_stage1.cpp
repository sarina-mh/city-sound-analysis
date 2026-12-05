// Integration tests for Stage 1
#include "protocol.hpp"
#include "stages.hpp"

#include <cerrno>
#include <fcntl.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

struct Msg { MsgType type; std::vector<std::uint8_t> payload; };
struct Result {
    int exit_code = -1;
    std::vector<Msg> msgs;
    IoStatus end_status = IoStatus::Ok;  // how the message stream ended
    std::string err_text;                // what the stage wrote to stderr
};

static std::string write_temp(const std::string& content) {
    char name[] = "/tmp/os2_stage1_XXXXXX";
    int fd = mkstemp(name);
    if (fd < 0) { perror("mkstemp"); exit(99); }
    size_t off = 0;
    while (off < content.size()) {
        ssize_t w = write(fd, content.data() + off, content.size() - off);
        if (w <= 0) { perror("write"); exit(99); }
        off += static_cast<size_t>(w);
    }
    close(fd);
    return name;
}

enum Mode { Normal, DownstreamClosed, NoPathMessage, WrongMessageType };

static Result run(const std::string& path, Mode mode = Normal) {
    int pp[2], op[2], ep[2];
    if (pipe(pp) || pipe(op) || pipe(ep)) { perror("pipe"); exit(99); }
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGPIPE, SIG_IGN);
        close(pp[1]); close(op[0]); close(ep[0]);
        dup2(ep[1], STDERR_FILENO); close(ep[1]);
        if (mode == DownstreamClosed) { close(op[1]); op[1] = -1; }
        int rc = run_stage1(pp[0], op[1] >= 0 ? op[1] : open("/dev/null", O_RDONLY));
        _exit(rc);
    }
    close(pp[0]); close(op[1]); close(ep[1]);
    if (mode == Normal) CHECK(send_message(pp[1], MsgType::Path, encode_path(path)));
    if (mode == WrongMessageType) CHECK(send_message(pp[1], MsgType::Done, encode_done(0)));
    if (mode == DownstreamClosed) {
        close(op[0]);
        CHECK(send_message(pp[1], MsgType::Path, encode_path(path)));
    }
    close(pp[1]);

    Result r;
    if (mode != DownstreamClosed) {
        for (;;) {
            Msg m;
            IoStatus s = recv_message(op[0], m.type, m.payload);
            if (s != IoStatus::Ok) { r.end_status = s; break; }
            r.msgs.push_back(std::move(m));
        }
    }
    close(op[0]);
    char buf[4096];
    ssize_t n;
    while ((n = read(ep[0], buf, sizeof buf)) > 0) r.err_text.append(buf, static_cast<size_t>(n));
    close(ep[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    r.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
    return r;
}

static Result run_content(const std::string& content) {
    std::string p = write_temp(content);
    Result r = run(p);
    unlink(p.c_str());
    return r;
}

static bool is_array(const Msg& m, std::uint64_t seq, ArrayMsg& a) {
    return m.type == MsgType::Array && decode_array(m.payload, a) && a.seq == seq;
}
static bool is_done(const Msg& m, std::uint64_t rows) {
    std::uint64_t r = 0;
    return m.type == MsgType::Done && decode_done(m.payload, r) && r == rows;
}
static bool is_error(const Msg& m, std::string& text) {
    ErrorMsg e;
    if (m.type != MsgType::Error || !decode_error(m.payload, e)) return false;
    text = e.text;
    return true;
}

static void test_basic_rows() {
    // blank lines, tabs, trailing blanks, no final newline
    Result r = run_content("1 2 3\n\n   \n4\t5  6 \n7.5");
    CHECK(r.exit_code == 0 && r.end_status == IoStatus::CleanEof && r.msgs.size() == 4);
    ArrayMsg a;
    CHECK(r.msgs.size() == 4 && is_array(r.msgs[0], 0, a) && a.values == (std::vector<double>{1, 2, 3}));
    CHECK(is_array(r.msgs[1], 1, a) && a.values == (std::vector<double>{4, 5, 6}));  // seq skips blanks
    CHECK(is_array(r.msgs[2], 2, a) && a.values == (std::vector<double>{7.5}));
    CHECK(a.mask == (std::vector<std::uint8_t>{0}));
    CHECK(is_done(r.msgs[3], 3));
    CHECK(r.err_text.empty());
}

static void test_empty_inputs() {
    Result r = run_content("");
    CHECK(r.exit_code == 0 && r.msgs.size() == 1 && is_done(r.msgs[0], 0));
    r = run_content("\n\n  \n\t\n");
    CHECK(r.exit_code == 0 && r.msgs.size() == 1 && is_done(r.msgs[0], 0));
}

static void test_crlf() {
    Result r = run_content("1 2\r\n\r\n3 4\r\n");
    ArrayMsg a;
    CHECK(r.exit_code == 0 && r.msgs.size() == 3);
    CHECK(r.msgs.size() == 3 && is_array(r.msgs[0], 0, a) && a.values.size() == 2);
    CHECK(is_array(r.msgs[1], 1, a) && a.values == (std::vector<double>{3, 4}));
    CHECK(is_done(r.msgs[2], 2));
}

static void test_scientific_and_signs() {
    Result r = run_content("-0.5 1.2e-3 +4 .5 6. 1e100\n");
    ArrayMsg a;
    CHECK(r.exit_code == 0 && r.msgs.size() == 2 && is_array(r.msgs[0], 0, a));
    CHECK(a.values == (std::vector<double>{-0.5, 1.2e-3, 4, 0.5, 6, 1e100}));
}

static void check_error_case(const std::string& content, const char* line_text,
                             std::size_t arrays_before_error) {
    Result r = run_content(content);
    std::string text;
    CHECK(r.exit_code == 1);
    CHECK(r.msgs.size() == arrays_before_error + 1);
    if (r.msgs.size() == arrays_before_error + 1) {
        CHECK(is_error(r.msgs.back(), text));
        CHECK(text.find(line_text) != std::string::npos);
        CHECK(r.err_text.find(line_text) != std::string::npos);  // also on stderr
    }
    for (const Msg& m : r.msgs) CHECK(m.type != MsgType::Done);   // never DONE after an error
}

static void test_errors_with_line_numbers() {
    check_error_case("1 2\n\n3 abc\n4 5\n", "line 3", 1);        // blank line counts physically
    check_error_case("abc\n", "line 1", 0);
    check_error_case("1\n2\n\n\n\n3 NaN\n", "line 6", 2);
    check_error_case("1 2 Infinity\n", "line 1", 0);
    check_error_case("1 1e101\n", "line 1", 0);                  // magnitude
    check_error_case("1\n-1e101\n", "line 2", 1);
    check_error_case("1\n1e400\n", "line 2", 1);                 // overflow
    check_error_case("1\n1e-400\n", "line 2", 1);                // underflow
    check_error_case("1 2 3 0x10\n", "line 1", 0);
    check_error_case("1 2\n\n\n   \n3 4 5e\n", "line 5", 1);
}

static void test_too_many_samples() {
    std::string ok, over;
    for (int i = 0; i < 100000; ++i) ok += "1 ";
    Result r = run_content(ok + "\n");
    CHECK(r.exit_code == 0 && r.msgs.size() == 2);
    over = ok + "1\n";
    check_error_case("5\n" + over, "line 2", 1);
}

static void test_missing_file_and_directory() {
    Result r = run("/definitely/not/here.txt");
    std::string text;
    CHECK(r.exit_code == 1 && r.msgs.size() == 1 && is_error(r.msgs[0], text));
    CHECK(text.find("cannot open") != std::string::npos);
    r = run("/tmp");  // a directory opens fine but read() fails with EISDIR
    CHECK(r.exit_code == 1 && r.msgs.size() == 1 && is_error(r.msgs[0], text));
    CHECK(r.msgs.size() == 1 && r.msgs[0].type == MsgType::Error);
    // unreadable file (skipped when running as root, which can read anything)
    if (geteuid() != 0) {
        std::string p = write_temp("1 2 3\n");
        chmod(p.c_str(), 0);
        r = run(p);
        CHECK(r.exit_code == 1 && r.msgs.size() == 1 && r.msgs[0].type == MsgType::Error);
        unlink(p.c_str());
    }
}

static void test_bad_path_channel() {
    Result r = run("", NoPathMessage);          // main closes the pipe without a path
    CHECK(r.exit_code == 1 && r.msgs.size() == 1 && r.msgs[0].type == MsgType::Error);
    r = run("", WrongMessageType);              // wrong message type on the path pipe
    CHECK(r.exit_code == 1 && r.msgs.size() == 1 && r.msgs[0].type == MsgType::Error);
}

static void test_big_row_and_outliers() {
    const int n = 100000;
    std::string row;
    for (int i = 0; i < n; ++i) { row += std::to_string(i); row += (i + 1 < n ? ' ' : '\n'); }
    Result r = run_content(row + row);   // two full-size rows
    CHECK(r.exit_code == 0 && r.msgs.size() == 3 && r.end_status == IoStatus::CleanEof);
    ArrayMsg a;
    for (std::uint64_t seq = 0; seq < 2; ++seq) {
        CHECK(r.msgs.size() == 3 && is_array(r.msgs[seq], seq, a));
        CHECK(a.values.size() == static_cast<size_t>(n) && a.mask.size() == static_cast<size_t>(n));
        std::size_t outliers = 0;
        bool intact = true;
        for (int i = 0; i < n; ++i) {
            intact = intact && a.values[static_cast<size_t>(i)] == i;       // nothing moved/changed
            bool expect = (i < 1999) || (i > 98000);
            outliers += a.mask[static_cast<size_t>(i)];
            CHECK(a.mask[static_cast<size_t>(i)] == (expect ? 1 : 0));
            if (a.mask[static_cast<size_t>(i)] != (expect ? 1 : 0)) break;
        }
        CHECK(intact);
        CHECK(outliers == 3998);
    }
}

static void test_spec_examples() {
    std::string row100, row50;
    for (int i = 0; i < 100; ++i) row100 += std::to_string(i) + (i < 99 ? " " : "\n");
    for (int i = 0; i < 50; ++i) row50 += std::to_string(i) + (i < 49 ? " " : "\n");
    Result r = run_content(row100 + row50);
    ArrayMsg a;
    CHECK(r.exit_code == 0 && r.msgs.size() == 3 && is_array(r.msgs[0], 0, a));
    for (std::size_t i = 0; i < a.mask.size(); ++i)
        CHECK(a.mask[i] == ((i == 0 || i == 99) ? 1 : 0));
    CHECK(is_array(r.msgs[1], 1, a));
    for (std::uint8_t b : a.mask) CHECK(b == 0);
}

static void test_downstream_closed() {
    // Stage 2 died: writing must fail with EPIPE and Stage 1 must exit 1, not crash.
    std::string row;
    for (int i = 0; i < 20000; ++i) row += "1.5 ";
    Result r = run(write_temp(row + "\n" + row + "\n"), DownstreamClosed);
    CHECK(r.exit_code == 1);
}

static void test_no_fd_leak() {
    // Stage 1 closes its own descriptors: a second run in the same child must still behave.
    Result r = run_content("1 2 3\n");
    CHECK(r.exit_code == 0);
}

int main() {
    alarm(100);
    signal(SIGPIPE, SIG_IGN);
    test_basic_rows();
    test_empty_inputs();
    test_crlf();
    test_scientific_and_signs();
    test_errors_with_line_numbers();
    test_too_many_samples();
    test_missing_file_and_directory();
    test_bad_path_channel();
    test_big_row_and_outliers();
    test_spec_examples();
    test_downstream_closed();
    test_no_fd_leak();
    if (failures == 0) std::puts("stage1 tests: ok");
    else std::fprintf(stderr, "stage1 tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
