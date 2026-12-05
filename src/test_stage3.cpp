// Integration tests for Stage 3 and its worker processes.
// run_stage3() runs in a forked child (with test hooks installed) and is fed
// normalized rows directly, so every expected value is known exactly.
#include "processing.hpp"
#include "protocol.hpp"
#include "stages.hpp"
#include "window_workers.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sstream>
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
using V = std::vector<double>;
using M = std::vector<std::uint8_t>;

// ---------------------------------------------------------------- hooks (run inside Stage 3 / workers)
enum WorkerMode { Audit = 0, ReverseDelay, ExitBeforeSend, WrongWindowId, PartialMessage, KillSelf, GarbageBytes, ExtraData, ExitNonzeroAfterReply };
static int g_log_fd = -1;
static int g_mode = Audit;
static long g_fail_window = -1;   // for failure modes: only this window misbehaves
static long g_total_windows = 0;  // for ReverseDelay
static std::size_t g_W = 2;       // window size of the current run

static void log_line(const char* fmt, long a, long b, long c) {
    char buf[128];
    int n = std::snprintf(buf, sizeof buf, fmt, a, b, c);
    if (n > 0) (void)!write(g_log_fd, buf, static_cast<size_t>(n));
}
static void hook_on_fork(std::size_t window, pid_t pid, std::size_t live) {
    log_line("F %ld %ld %ld\n", static_cast<long>(window), static_cast<long>(pid), static_cast<long>(live));
}
static void hook_on_reap(pid_t pid, std::size_t live) {
    log_line("R %ld %ld %ld\n", static_cast<long>(pid), static_cast<long>(live), 0);
}
// number of descriptors the worker holds besides 0,1,2, the test log and its result pipe
static long count_extra_fds(int result_fd) {
    DIR* d = opendir("/proc/self/fd");
    if (!d) return -1;
    int dfd = dirfd(d);
    long extra = 0;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        int fd = std::atoi(e->d_name);
        if (fd <= 2 || fd == dfd || fd == g_log_fd || fd == result_fd) continue;
        ++extra;
    }
    closedir(d);
    return extra;
}
static void hook_in_worker(std::size_t window, int result_fd) {
    log_line("W %ld %ld %ld\n", static_cast<long>(window), count_extra_fds(result_fd), 0);
    const bool target = (g_fail_window < 0) || (static_cast<long>(window) == g_fail_window);
    switch (g_mode) {
        case ReverseDelay:  // window 0 finishes LAST
            usleep(static_cast<useconds_t>(std::max<long>(0, g_total_windows - static_cast<long>(window)) * 40000));
            break;
        case ExitBeforeSend:
            if (target) _exit(3);
            break;
        case WrongWindowId:
            if (target) {
                WorkerResultMsg m; m.window_id = static_cast<std::uint32_t>(window + 100); m.values = V(2, 0.5);
                send_message(result_fd, MsgType::WorkerResult, encode_worker_result(m));
                _exit(0);
            }
            break;
        case PartialMessage:
            if (target) {
                std::uint8_t part[3] = {static_cast<std::uint8_t>(MsgType::WorkerResult), 8, 0};
                (void)!write(result_fd, part, 3);
                _exit(0);
            }
            break;
        case KillSelf:
            if (target) raise(SIGKILL);
            break;
        case GarbageBytes:
            if (target) {
                std::uint8_t junk[5] = {0x63, 1, 2, 3, 4};   // unknown message type
                (void)!write(result_fd, junk, 5);
                _exit(0);
            }
            break;
        case ExitNonzeroAfterReply:   // a perfectly valid reply, but the worker then exits with status 5
            if (target) {
                WorkerResultMsg m; m.window_id = static_cast<std::uint32_t>(window); m.values = V(g_W, 0.5);
                send_message(result_fd, MsgType::WorkerResult, encode_worker_result(m));
                close(result_fd);
                _exit(5);
            }
            break;
        case ExtraData:   // valid reply followed by more bytes
            if (target) {
                WorkerResultMsg m; m.window_id = static_cast<std::uint32_t>(window); m.values = V(2, 0.5);
                send_message(result_fd, MsgType::WorkerResult, encode_worker_result(m));
                send_message(result_fd, MsgType::Done, encode_done(0));
                _exit(0);
            }
            break;
        default: break;
    }
}

// ---------------------------------------------------------------- harness
struct Msg { MsgType type; Bytes payload; };
struct Event { char kind; long a, b, c; };
struct Result {
    int exit_code = -1;
    std::vector<Msg> msgs;
    std::vector<Event> events;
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
struct Row { V values; M mask; };

static Result run(const std::vector<Row>& rows, std::size_t W, unsigned C, int mode = Audit,
                  long fail_window = -1) {
    Bytes input;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        ArrayMsg a; a.seq = i; a.values = rows[i].values; a.mask = rows[i].mask;
        Bytes f = frame(MsgType::Array, encode_array(a));
        input.insert(input.end(), f.begin(), f.end());
    }
    Bytes d = frame(MsgType::Done, encode_done(rows.size()));
    input.insert(input.end(), d.begin(), d.end());

    int in[2], out[2], ep[2], lg[2];
    if (pipe(in) || pipe(out) || pipe(ep) || pipe(lg)) { perror("pipe"); exit(99); }
    pid_t stage = fork();
    if (stage == 0) {
        signal(SIGPIPE, SIG_IGN);
        close(in[1]); close(out[0]); close(ep[0]); close(lg[0]);
        dup2(ep[1], STDERR_FILENO); close(ep[1]);
        g_log_fd = lg[1];
        g_mode = mode;
        g_fail_window = fail_window;
        long total = 0;
        for (const Row& r : rows) total += static_cast<long>(r.values.size() / W);
        g_total_windows = total;
        g_W = W;
        g_worker_hooks.on_fork = hook_on_fork;
        g_worker_hooks.on_reap = hook_on_reap;
        g_worker_hooks.in_worker = hook_in_worker;
        _exit(run_stage3(in[0], out[1], W, C));
    }
    pid_t feeder = fork();
    if (feeder == 0) {
        signal(SIGPIPE, SIG_IGN);
        close(in[0]); close(out[0]); close(out[1]); close(ep[0]); close(ep[1]); close(lg[0]); close(lg[1]);
        bool ok = write_all(in[1], input.data(), input.size());
        close(in[1]);
        _exit(ok ? 0 : 1);
    }
    close(in[0]); close(in[1]); close(out[1]); close(ep[1]); close(lg[1]);

    Result r;
    for (;;) {
        Msg m;
        IoStatus s = recv_message(out[0], m.type, m.payload);
        if (s != IoStatus::Ok) break;
        r.msgs.push_back(std::move(m));
    }
    close(out[0]);
    std::string log;
    char buf[4096];
    ssize_t n;
    while ((n = read(lg[0], buf, sizeof buf)) > 0) log.append(buf, static_cast<size_t>(n));
    close(lg[0]);
    while ((n = read(ep[0], buf, sizeof buf)) > 0) r.err_text.append(buf, static_cast<size_t>(n));
    close(ep[0]);
    int st = 0;
    waitpid(stage, &st, 0);
    r.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
    waitpid(feeder, &st, 0);

    std::istringstream is(log);
    std::string line;
    while (std::getline(is, line)) {
        Event e{line[0], 0, 0, 0};
        std::sscanf(line.c_str() + 1, "%ld %ld %ld", &e.a, &e.b, &e.c);
        r.events.push_back(e);
    }
    return r;
}

// ---------------------------------------------------------------- helpers
static bool near_eq(const V& a, const V& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::fabs(a[i] - b[i]) > 1e-12) return false;
    return true;
}
static V brute(const V& v, const M& m) {
    V out(v);
    const long W = static_cast<long>(v.size());
    for (long i = 0; i < W; ++i) {
        if (!m[i]) continue;
        long l = i - 1; while (l >= 0 && m[l]) --l;
        long r = i + 1; while (r < W && m[r]) ++r;
        if (l >= 0 && r < W) out[i] = (v[l] + v[r]) / 2.0;
        else if (l >= 0) out[i] = v[l];
        else if (r < W) out[i] = v[r];
        else out[i] = 0.0;
    }
    return out;
}
// expected RowResult values for a row: K*W values, window by window
static V expected_values(const Row& row, std::size_t W) {
    V out;
    const std::size_t K = row.values.size() / W;
    for (std::size_t j = 0; j < K; ++j) {
        V w(row.values.begin() + static_cast<long>(j * W), row.values.begin() + static_cast<long>((j + 1) * W));
        M m(row.mask.begin() + static_cast<long>(j * W), row.mask.begin() + static_cast<long>((j + 1) * W));
        V r = brute(w, m);
        out.insert(out.end(), r.begin(), r.end());
    }
    return out;
}
static bool row_result(const Msg& m, std::uint64_t seq, std::uint32_t chunks, V& values) {
    RowResultMsg r;
    if (m.type != MsgType::RowResult || !decode_row_result(m.payload, r)) return false;
    values = r.values;
    return r.seq == seq && r.chunk_count == chunks;
}
static bool is_done(const Msg& m, std::uint64_t rows) {
    std::uint64_t r = 0;
    return m.type == MsgType::Done && decode_done(m.payload, r) && r == rows;
}
struct Stats { long forks = 0, reaps = 0, max_live = 0, workers_seen = 0, bad_fd_workers = 0; bool fork_while_live_ge2 = false; };
static Stats stats(const Result& r) {
    Stats s;
    for (const Event& e : r.events) {
        if (e.kind == 'F') { ++s.forks; s.max_live = std::max(s.max_live, e.c); if (e.c >= 2) s.fork_while_live_ge2 = true; }
        if (e.kind == 'R') ++s.reaps;
        if (e.kind == 'W') { ++s.workers_seen; if (e.b != 0) ++s.bad_fd_workers; }
    }
    return s;
}

// verifies a whole successful run: rows, ordering, values, DONE
static void check_success(const Result& r, const std::vector<Row>& rows, std::size_t W) {
    CHECK(r.exit_code == 0);
    CHECK(r.msgs.size() == rows.size() + 1);
    if (r.msgs.size() != rows.size() + 1) return;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        V got;
        std::uint32_t K = static_cast<std::uint32_t>(rows[i].values.size() / W);
        CHECK(row_result(r.msgs[i], i, K, got));
        CHECK(near_eq(got, expected_values(rows[i], W)));
    }
    CHECK(is_done(r.msgs.back(), rows.size()));
}

static Row make_row(const V& v, const M& m) { return Row{v, m}; }

// ---------------------------------------------------------------- tests
static void test_spec_repair_example() {
    // project text: values .10 .90 .80 .40, mask 0 1 1 0 -> .10 .25 .25 .40
    std::vector<Row> rows = {make_row({0.10, 0.90, 0.80, 0.40}, {0, 1, 1, 0})};
    Result r = run(rows, 4, 2);
    CHECK(r.exit_code == 0 && r.msgs.size() == 2);
    V got;
    CHECK(r.msgs.size() == 2 && row_result(r.msgs[0], 0, 1, got) && near_eq(got, {0.10, 0.25, 0.25, 0.40}));
}

static void test_window_counts_and_boundaries() {
    const std::size_t W = 5;
    std::vector<Row> rows;
    long total_windows = 0;
    for (std::size_t n : {1u, 4u, 5u, 6u, 9u, 10u, 11u, 14u, 15u, 16u}) {
        V v(n); M m(n, 0);
        for (std::size_t i = 0; i < n; ++i) v[i] = (static_cast<double>(i) + 1) / 20.0;
        rows.push_back(make_row(v, m));
        total_windows += static_cast<long>(n / W);
    }
    Result r = run(rows, W, 3);
    check_success(r, rows, W);
    Stats s = stats(r);
    CHECK(s.forks == total_windows);          // exactly one worker per full window
    CHECK(s.reaps == total_windows);          // every worker was waited for
    CHECK(s.workers_seen == total_windows);
    // K == 0 rows produce a zero-chunk result and no worker
    V got;
    CHECK(row_result(r.msgs[0], 0, 0, got) && got.empty());   // n = 1
    CHECK(row_result(r.msgs[1], 1, 0, got) && got.empty());   // n = 4 = W-1
    CHECK(row_result(r.msgs[2], 2, 1, got) && got.size() == 5);  // n = 5 = W
}

static void test_only_short_rows_fork_nothing() {
    std::vector<Row> rows = {make_row({0.1, 0.2}, {0, 1}), make_row({0.3}, {0})};
    Result r = run(rows, 4, 4);
    check_success(r, rows, 4);
    CHECK(stats(r).forks == 0);
}

static void test_window_isolation_and_tail() {
    const std::size_t W = 4;
    // window 0 ends with a healthy 0.4; window 1 STARTS with an outlier: it must NOT use 0.4
    // window 1 ends with an outlier followed by an incomplete tail of healthy samples: tail unused
    Row a = make_row({0.1, 0.2, 0.3, 0.4,  0.9, 0.5, 0.6, 0.7,  0.0, 0.0, 0.0},
                     {0,   0,   0,   0,    1,   0,   0,   0,    0,   0,   0});
    Row b = make_row({0.5, 0.6, 0.7, 0.9,  0.0, 0.0, 0.0},
                     {0,   0,   0,   1,    0,   0,   0});
    // outliers inside the dropped tail never appear in the output
    Row c = make_row({0.5, 0.5, 0.5, 0.5,  0.9, 0.9},
                     {0,   0,   0,   0,    1,   1});
    // a window made only of outliers becomes zeros, between two healthy windows
    Row d = make_row({0.2, 0.3, 0.4, 0.5,  0.8, 0.9, 0.7, 0.6,  0.1, 0.1, 0.1, 0.1},
                     {0,   0,   0,   0,    1,   1,   1,   1,    0,   0,   0,   0});
    std::vector<Row> rows = {a, b, c, d};
    Result r = run(rows, W, 2);
    check_success(r, rows, W);
    V got;
    CHECK(row_result(r.msgs[0], 0, 2, got) && near_eq(got, {0.1, 0.2, 0.3, 0.4,  0.5, 0.5, 0.6, 0.7}));
    CHECK(row_result(r.msgs[1], 1, 1, got) && near_eq(got, {0.5, 0.6, 0.7, 0.7}));
    CHECK(row_result(r.msgs[2], 2, 1, got) && near_eq(got, {0.5, 0.5, 0.5, 0.5}));
    CHECK(row_result(r.msgs[3], 3, 3, got) && near_eq(got, {0.2, 0.3, 0.4, 0.5,  0, 0, 0, 0,  0.1, 0.1, 0.1, 0.1}));
}

static void test_worker_cap_and_concurrency() {
    for (unsigned C = 1; C <= 4; ++C) {
        for (std::size_t K : {1u, 2u, 3u, 4u, 5u, 8u, 10u, 13u}) {
            const std::size_t W = 2;
            V v(K * W + 1);
            for (std::size_t i = 0; i < v.size(); ++i) v[i] = static_cast<double>(i) / 100.0;
            std::vector<Row> rows = {make_row(v, M(v.size(), 0)), make_row(v, M(v.size(), 0))};
            Result r = run(rows, W, C);
            check_success(r, rows, W);
            Stats s = stats(r);
            CHECK(s.forks == static_cast<long>(2 * K));
            CHECK(s.reaps == s.forks);
            CHECK(s.max_live <= static_cast<long>(C));                      // the cap is never exceeded
            CHECK(s.max_live == static_cast<long>(std::min<std::size_t>(C, K)));  // and it is really used
            if (C > 1 && K >= 2) CHECK(s.fork_while_live_ge2);               // real concurrency, not fork+wait
            // between two rows nothing stays unreaped
            long live_after_each_reap_min = 1 << 30;
            for (const Event& e : r.events) if (e.kind == 'R') live_after_each_reap_min = std::min(live_after_each_reap_min, e.b);
            CHECK(live_after_each_reap_min == 0);
        }
    }
}

static void test_order_with_out_of_order_finish() {
    // window 0 finishes last; the result must still be in window order
    const std::size_t W = 2, K = 8;
    V v(K * W); M m(K * W, 0);
    for (std::size_t j = 0; j < K; ++j) { v[j * W] = j / 10.0; v[j * W + 1] = j / 10.0 + 0.01; }
    std::vector<Row> rows = {make_row(v, m)};
    Result r = run(rows, W, 4, ReverseDelay);
    check_success(r, rows, W);
    V got;
    CHECK(r.msgs.size() == 2 && row_result(r.msgs[0], 0, K, got) && near_eq(got, v));
}

static void test_worker_descriptors() {
    const std::size_t W = 3;
    V v(30, 0.5); M m(30, 0); m[4] = 1;
    std::vector<Row> rows = {make_row(v, m), make_row(v, m)};
    Result r = run(rows, W, 4);
    check_success(r, rows, W);
    Stats s = stats(r);
    CHECK(s.workers_seen == 20);
    CHECK(s.bad_fd_workers == 0);   // a worker holds only its own pipe's write end
}

static void test_large_windows() {
    // 352 KB replies: bigger than the pipe buffer, so waitpid-before-read would hang
    unsigned st = 5;
    auto rnd = [&]() { st = st * 1664525u + 1013904223u; return (st >> 8) % 100000; };
    for (unsigned C : {1u, 2u, 4u}) {
        std::vector<Row> rows;
        for (std::size_t n : {100000u, 88200u, 44100u, 44099u}) {
            V v(n); M m(n, 0);
            for (std::size_t i = 0; i < n; ++i) { v[i] = rnd() / 100000.0; m[i] = (rnd() % 50 == 0) ? 1 : 0; }
            m[0] = 1; m[44099] = (n > 44099) ? 1 : 0; m[44100 % n] = 1;
            rows.push_back(make_row(v, m));
        }
        Result r = run(rows, 44100, C);
        check_success(r, rows, 44100);
        Stats s = stats(r);
        CHECK(s.forks == 2 + 2 + 1 + 0);
        CHECK(s.reaps == s.forks);
    }
}

static void check_failure(const Result& r, long expect_forks, const char* name) {
    Stats s = stats(r);
    bool has_error = false, has_done = false;
    for (const Msg& m : r.msgs) { has_error |= m.type == MsgType::Error; has_done |= m.type == MsgType::Done; }
    if (r.exit_code != 1 || !has_error || has_done || s.reaps != s.forks || (expect_forks >= 0 && s.forks != expect_forks))
        std::fprintf(stderr, "  failure case '%s': exit=%d error=%d done=%d forks=%ld reaps=%ld\n", name,
                     r.exit_code, has_error, has_done, s.forks, s.reaps);
    CHECK(r.exit_code == 1);          // clean failure, not a crash or a hang
    CHECK(has_error);                 // main is told
    CHECK(!has_done);                 // never a success marker after a failure
    CHECK(s.reaps == s.forks);        // every created worker was waited for (no zombies)
    if (expect_forks >= 0) CHECK(s.forks == expect_forks);
}

static void test_worker_failures() {
    const std::size_t W = 2, K = 10;
    V v(K * W, 0.5); M m(K * W, 0);
    std::vector<Row> rows = {make_row(v, m)};
    struct Case { int mode; const char* name; };
    const Case cases[] = {{ExitBeforeSend, "exit before sending"}, {WrongWindowId, "wrong window id"},
                          {PartialMessage, "partial message"}, {KillSelf, "killed by signal"},
                          {GarbageBytes, "garbage bytes"}, {ExtraData, "data after the reply"},
                          {ExitNonzeroAfterReply, "valid reply but non-zero exit status"}};
    for (const Case& c : cases) {
        // window 1 fails inside the first batch (C = 2): the batch is finished, later batches never start
        Result r = run(rows, W, 2, c.mode, 1);
        check_failure(r, 2, c.name);
        CHECK(r.msgs.empty() || r.msgs.back().type == MsgType::Error);
        // window 4 fails in the third batch: the earlier batches were fine
        r = run(rows, W, 2, c.mode, 4);
        check_failure(r, 6, c.name);
        // every worker of the batch misbehaves, with the largest cap
        r = run(rows, W, 4, c.mode, -1);
        check_failure(r, 4, c.name);
    }
    // rows before the failing row are still delivered in order
    std::vector<Row> two = {make_row(V(4, 0.25), M(4, 0)), make_row(v, m)};
    Result r = run(two, W, 3, ExitBeforeSend, 7);
    check_failure(r, -1, "second row fails");
    V got;
    CHECK(r.msgs.size() >= 1 && row_result(r.msgs[0], 0, 2, got));
}

static void on_alarm(int) {
    static const char msg[] = "test_stage3: TIMEOUT (hang detected)\n";
    (void)!write(2, msg, sizeof msg - 1);
    kill(0, SIGKILL);  // whole process group: no orphaned children are left behind
}

int main() {
    setpgid(0, 0);  // own process group so the alarm handler can clean up everything
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alarm;
    sigaction(SIGALRM, &sa, nullptr);
    alarm(120);
    signal(SIGPIPE, SIG_IGN);
    test_spec_repair_example();
    test_window_counts_and_boundaries();
    test_only_short_rows_fork_nothing();
    test_window_isolation_and_tail();
    test_worker_cap_and_concurrency();
    test_order_with_out_of_order_finish();
    test_worker_descriptors();
    test_large_windows();
    test_worker_failures();
    if (failures == 0) std::puts("stage3 tests: ok");
    else std::fprintf(stderr, "stage3 tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
