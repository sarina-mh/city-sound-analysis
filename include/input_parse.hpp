#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Largest allowed absolute value of an input number.
constexpr double kMaxAbsValue = 1e100;

bool is_blank_line(const std::string& line);

bool parse_line(const std::string& line, std::vector<double>& out, std::string& err);

std::vector<std::uint8_t> detect_outliers(const std::vector<double>& x);

class LineReader {
public:
    enum class Status { Line, Eof, TooLong, IoError };
    LineReader(int fd, std::size_t max_line_bytes);
    Status next(std::string& line);
    int last_errno() const { return errno_; }

private:
    int fd_;
    std::size_t max_line_;
    std::vector<char> buf_;
    std::size_t pos_ = 0;
    std::size_t len_ = 0;
    bool eof_ = false;
    int errno_ = 0;
};
