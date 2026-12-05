// Unit tests for number parsing, outlier detection and the line reader.
#include "input_parse.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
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

static bool parses(const std::string& line, std::vector<double>& out) {
    std::string err;
    return parse_line(line, out, err);
}
static bool rejects(const std::string& line) {
    std::vector<double> out;
    std::string err;
    return !parse_line(line, out, err) && !err.empty();
}

static void test_valid_numbers() {
    std::vector<double> v;
    CHECK(parses("-0.5 1.2e-3", v) && v.size() == 2 && v[0] == -0.5 && v[1] == 1.2e-3);
    CHECK(parses("1 2 3", v) && v.size() == 3);
    CHECK(parses("  1\t\t2   3 \t ", v) && v.size() == 3);        // tabs, runs of blanks
    CHECK(parses("+.5e-3", v) && v.size() == 1 && v[0] == 0.5e-3);
    CHECK(parses("5.", v) && v[0] == 5.0);
    CHECK(parses(".5", v) && v[0] == 0.5);
    CHECK(parses("00012", v) && v[0] == 12.0);
    CHECK(parses("+0 -0 0.0 0e0", v) && v.size() == 4);
    CHECK(parses("1E5 1e+5 1e05", v) && v[0] == 1e5 && v[1] == 1e5 && v[2] == 1e5);
    CHECK(parses("1e100 -1e100", v) && v[0] == 1e100 && v[1] == -1e100);  // limit is inclusive
    CHECK(parses("1.0000000000000001e100", v) && v[0] == 1e100);  // limit applies to the converted double
    CHECK(parses("123456789012345678901234567890", v) && v[0] > 1e29);
    CHECK(parses("0.1234567890123456789", v));
}

static void test_invalid_tokens() {
    const char* bad[] = {"abc", "abc12", "x0", "10x", "Infinity", "-Infinity", "inf", "NaN", "nan",
                         "1e", "e5", "1e+", "--1", "+-1", "1.2.3", ".", "+", "-", "+.", "0x10",
                         "1,5", "1_000", "1e5.5", "1 2 x 3", "٣", "1\v2", "1f"};
    for (const char* b : bad) {
        CHECK(rejects(b));
        CHECK(rejects(std::string("1 2 ") + b));  // also when it is not the first token
        CHECK(rejects(std::string(b) + " 1 2"));
    }
    CHECK(rejects(std::string("1 2\0 3", 6)));  // embedded NUL byte
    // conversion errors must be failures
    CHECK(rejects("1e400"));    // overflow
    CHECK(rejects("-1e400"));
    CHECK(rejects("1e-400"));   // underflow
    CHECK(rejects("1e-320"));   // denormal: strtod reports ERANGE
    // magnitude limit
    CHECK(rejects("1e101"));
    CHECK(rejects("-1e101"));
    CHECK(rejects("100000000000000000000000000000000000000000000000000000000000000000000000"
                  "000000000000000000000000000000000"));  // 1e102 written out
    CHECK(rejects("1.000000000000001e100"));             // clearly above the limit as a double
}

static void test_sample_limit() {
    std::vector<double> v;
    std::string ok, over;
    for (std::size_t i = 0; i < kMaxSamples; ++i) ok += "1 ";
    CHECK(parses(ok, v) && v.size() == kMaxSamples);
    over = ok + "1";
    CHECK(rejects(over));
}

static void test_blank_lines() {
    CHECK(is_blank_line(""));
    CHECK(is_blank_line("   "));
    CHECK(is_blank_line(" \t \t"));
    CHECK(is_blank_line("\r"));
    CHECK(!is_blank_line(" 1 "));
    CHECK(!is_blank_line("x"));
    CHECK(!is_blank_line(std::string("\0", 1)));
}

// reference: straight from the spec text
static std::vector<std::uint8_t> reference_mask(const std::vector<double>& x) {
    std::size_t n = x.size();
    std::vector<std::uint8_t> m(n, 0);
    if (n < 50) return m;
    std::vector<double> s = x;
    std::sort(s.begin(), s.end());
    double L = s[(n - 1) / 50], U = s[(49 * (n - 1) + 49) / 50];
    for (std::size_t i = 0; i < n; ++i) m[i] = (x[i] < L || x[i] > U) ? 1 : 0;
    return m;
}
static std::vector<double> iota_vec(std::size_t n) {
    std::vector<double> v(n);
    for (std::size_t i = 0; i < n; ++i) v[i] = static_cast<double>(i);
    return v;
}
static std::vector<std::size_t> ones(const std::vector<std::uint8_t>& m) {
    std::vector<std::size_t> r;
    for (std::size_t i = 0; i < m.size(); ++i) if (m[i]) r.push_back(i);
    return r;
}

static void test_outliers() {
    // n < 50: never any outlier, even with a crazy value
    for (std::size_t n : {1u, 2u, 10u, 49u}) {
        std::vector<double> v = iota_vec(n);
        v.back() = 1e99;
        auto m = detect_outliers(v);
        CHECK(m.size() == n && ones(m).empty());
    }
    // 0..49: thresholds are s[0] and s[49] -> no outliers (spec example)
    CHECK(ones(detect_outliers(iota_vec(50))).empty());
    // 0..50 (n = 51): lower=1, upper=49 -> only first and last
    {
        auto m = detect_outliers(iota_vec(51));
        CHECK((ones(m) == std::vector<std::size_t>{0, 50}));
    }
    // 0..99: only 0 and 99 (spec example)
    {
        auto m = detect_outliers(iota_vec(100));
        CHECK((ones(m) == std::vector<std::size_t>{0, 99}));
    }
    // order is preserved: reversed input marks reversed positions
    {
        std::vector<double> v = iota_vec(100);
        std::reverse(v.begin(), v.end());
        auto m = detect_outliers(v);
        CHECK((ones(m) == std::vector<std::size_t>{0, 99}));
        CHECK(v[0] == 99 && v[99] == 0);  // input untouched
    }
    // equality with the thresholds means healthy: constant array has none
    CHECK(ones(detect_outliers(std::vector<double>(100, 7.0))).empty());
    // ties at the threshold: many equal low values -> L equals them, healthy
    {
        std::vector<double> v(100, 5.0);
        v[0] = 1.0; v[99] = 9.0;  // L = s[1] = 5, U = s[98] = 5
        auto m = detect_outliers(v);
        CHECK((ones(m) == std::vector<std::size_t>{0, 99}));
    }
    // negative values and mixed signs
    {
        std::vector<double> v = iota_vec(100);
        for (double& d : v) d = d - 50.0;
        CHECK((ones(detect_outliers(v)) == std::vector<std::size_t>{0, 99}));
    }
    // large rows: compare against the straight-from-the-spec reference
    for (std::size_t n : {50u, 51u, 99u, 100u, 101u, 149u, 150u, 151u, 1000u, 4999u, 100000u}) {
        std::vector<double> v(n);
        unsigned x = 12345u;
        for (double& d : v) { x = x * 1664525u + 1013904223u; d = static_cast<double>(x % 1000) - 500; }
        auto m = detect_outliers(v);
        CHECK(m.size() == n);
        CHECK(m == reference_mask(v));
    }
    // n = 100000 with distinct values: exact expected outlier count
    {
        auto m = detect_outliers(iota_vec(100000));
        CHECK(ones(m).size() == 1999u + 1999u);  // lower=1999, upper=98000
    }
    // every mask byte is 0 or 1
    for (std::uint8_t b : detect_outliers(iota_vec(500))) CHECK(b <= 1);
}

static void test_line_reader() {
    int fds[2];
    CHECK(pipe(fds) == 0);
    const std::string data = "one\ntwo\r\n\n  \nlast-without-newline";
    CHECK(write(fds[1], data.data(), data.size()) == static_cast<ssize_t>(data.size()));
    close(fds[1]);
    LineReader r(fds[0], 1000);
    std::string line;
    CHECK(r.next(line) == LineReader::Status::Line && line == "one");
    CHECK(r.next(line) == LineReader::Status::Line && line == "two");   // CR removed
    CHECK(r.next(line) == LineReader::Status::Line && line.empty());    // blank line is a line
    CHECK(r.next(line) == LineReader::Status::Line && line == "  ");
    CHECK(r.next(line) == LineReader::Status::Line && line == "last-without-newline");
    CHECK(r.next(line) == LineReader::Status::Eof);
    CHECK(r.next(line) == LineReader::Status::Eof);
    close(fds[0]);

    // line longer than the cap
    CHECK(pipe(fds) == 0);
    std::string big(200, 'x');
    big += "\n";
    CHECK(write(fds[1], big.data(), big.size()) == static_cast<ssize_t>(big.size()));
    close(fds[1]);
    LineReader r2(fds[0], 100);
    CHECK(r2.next(line) == LineReader::Status::TooLong);
    close(fds[0]);

    // read error (bad descriptor)
    LineReader r3(-1, 100);
    CHECK(r3.next(line) == LineReader::Status::IoError);
}

int main() {
    test_valid_numbers();
    test_invalid_tokens();
    test_sample_limit();
    test_blank_lines();
    test_outliers();
    test_line_reader();
    if (failures == 0) std::puts("input tests: ok");
    else std::fprintf(stderr, "input tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
