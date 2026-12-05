#include "input_parse.hpp"

#include "protocol.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::string printable(const char* tok, std::size_t len) {
    std::string out;
    for (std::size_t i = 0; i < len && i < 40; ++i) {
        unsigned char c = static_cast<unsigned char>(tok[i]);
        out += (c >= 32 && c < 127) ? static_cast<char>(c) : '?';
    }
    if (len > 40) out += "...";
    return out;
}

bool matches_number_grammar(const char* t, std::size_t n) {
    std::size_t i = 0;
    if (i < n && (t[i] == '+' || t[i] == '-')) ++i;
    std::size_t int_digits = 0;
    while (i < n && is_digit(t[i])) { ++i; ++int_digits; }
    if (int_digits > 0) {
        if (i < n && t[i] == '.') {
            ++i;
            while (i < n && is_digit(t[i])) ++i;
        }
    } else {
        if (i >= n || t[i] != '.') return false;
        ++i;
        std::size_t frac = 0;
        while (i < n && is_digit(t[i])) { ++i; ++frac; }
        if (frac == 0) return false;
    }
    if (i < n && (t[i] == 'e' || t[i] == 'E')) {
        ++i;
        if (i < n && (t[i] == '+' || t[i] == '-')) ++i;
        std::size_t exp_digits = 0;
        while (i < n && is_digit(t[i])) { ++i; ++exp_digits; }
        if (exp_digits == 0) return false;
    }
    return i == n;
}

bool parse_number(const char* tok, std::size_t len, double& value, std::string& err) {
    if (!matches_number_grammar(tok, len)) {
        err = "invalid numeric token '" + printable(tok, len) + "'";
        return false;
    }
    char* end = nullptr;
    errno = 0;
    double v = std::strtod(tok, &end);
    if (end != tok + len) {
        err = "invalid numeric token '" + printable(tok, len) + "'";
        return false;
    }
    if (errno == ERANGE) {
        err = "numeric conversion error (overflow/underflow) in '" + printable(tok, len) + "'";
        return false;
    }
    if (!std::isfinite(v)) {
        err = "non-finite value '" + printable(tok, len) + "'";
        return false;
    }
    if (std::fabs(v) > kMaxAbsValue) {
        err = "value '" + printable(tok, len) + "' exceeds 1e100 in absolute value";
        return false;
    }
    value = v;
    return true;
}

}  // namespace

bool is_blank_line(const std::string& line) {
    for (char c : line)
        if (c != ' ' && c != '\t' && c != '\r' && c != '\v' && c != '\f' && c != '\n')
            return false;
    return true;
}

bool parse_line(const std::string& line, std::vector<double>& out, std::string& err) {
    out.clear();
    const char* s = line.c_str();
    const std::size_t n = line.size();
    std::size_t i = 0;
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (i >= n) break;
        std::size_t start = i;
        while (i < n && s[i] != ' ' && s[i] != '\t') ++i;
        if (out.size() >= kMaxSamples) {
            err = "row has more than 100000 numbers";
            return false;
        }
        double v = 0;
        if (!parse_number(s + start, i - start, v, err)) return false;
        out.push_back(v);
    }
    return true;
}

std::vector<std::uint8_t> detect_outliers(const std::vector<double>& x) {
    const std::size_t n = x.size();
    std::vector<std::uint8_t> mask(n, 0);
    if (n < 50) return mask;

    std::vector<double> s(x);  // sorted COPY; x stays untouched
    std::sort(s.begin(), s.end());
    const std::size_t lower_index = (n - 1) / 50;
    const std::size_t upper_index = (49 * (n - 1) + 49) / 50;
    const double L = s[lower_index];
    const double U = s[upper_index];
    for (std::size_t i = 0; i < n; ++i)
        if (x[i] < L || x[i] > U) mask[i] = 1;
    return mask;
}

LineReader::LineReader(int fd, std::size_t max_line_bytes)
    : fd_(fd), max_line_(max_line_bytes), buf_(1 << 16) {}

LineReader::Status LineReader::next(std::string& line) {
    line.clear();
    for (;;) {
        if (pos_ == len_) {
            if (eof_) break;
            ssize_t r = ::read(fd_, buf_.data(), buf_.size());
            if (r > 0) { pos_ = 0; len_ = static_cast<std::size_t>(r); }
            else if (r == 0) { eof_ = true; break; }
            else if (errno == EINTR) continue;
            else { errno_ = errno; return Status::IoError; }
        }
        const char* start = buf_.data() + pos_;
        const char* nl = static_cast<const char*>(std::memchr(start, '\n', len_ - pos_));
        std::size_t take = nl ? static_cast<std::size_t>(nl - start) : len_ - pos_;
        if (line.size() + take > max_line_) return Status::TooLong;
        line.append(start, take);
        pos_ += take + (nl ? 1 : 0);
        if (nl) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return Status::Line;
        }
    }
    // end of file
    if (line.empty()) return Status::Eof;
    if (line.back() == '\r') line.pop_back();
    return Status::Line;  // last line without trailing newline
}
