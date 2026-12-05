// Unit tests for Min-Max normalization and range clamping.
#include "processing.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

static bool norm(const std::vector<double>& x, std::vector<double>& y) {
    std::string err;
    return normalize_minmax(x, y, err);
}
static bool near(double a, double b) { return std::fabs(a - b) < 1e-12; }

int main() {
    std::vector<double> y;

    // constant rows -> all zeros (including a single sample)
    CHECK(norm({5, 5, 5, 5}, y) && y == (std::vector<double>{0, 0, 0, 0}));
    CHECK(norm({42}, y) && y == (std::vector<double>{0}));
    CHECK(norm({-3.5, -3.5}, y) && y == (std::vector<double>{0, 0}));
    CHECK(norm({0, 0, 0}, y) && y == (std::vector<double>{0, 0, 0}));

    // simple scaling, positive / negative / mixed
    CHECK(norm({0, 5, 10}, y) && near(y[0], 0) && near(y[1], 0.5) && near(y[2], 1));
    CHECK(norm({-10, 0, 10}, y) && near(y[0], 0) && near(y[1], 0.5) && near(y[2], 1));
    CHECK(norm({-4, -2, -3}, y) && near(y[0], 0) && near(y[1], 1) && near(y[2], 0.5));
    CHECK(norm({2, 1}, y) && y == (std::vector<double>{1, 0}));      // order is kept
    CHECK(norm({1, 2, 3, 4}, y) && y.size() == 4);

    // every sample (even a wild outlier) takes part in min/max
    CHECK(norm({0, 1, 1000}, y) && near(y[0], 0) && near(y[1], 0.001) && near(y[2], 1));
    CHECK(norm({-1000, 0, 1}, y) && near(y[0], 0) && near(y[1], 1000.0 / 1001.0) && near(y[2], 1));

    // extreme magnitudes allowed by the input rules
    CHECK(norm({-1e100, 0, 1e100}, y) && near(y[0], 0) && near(y[1], 0.5) && near(y[2], 1));
    CHECK(norm({1e100, 1e100}, y) && y == (std::vector<double>{0, 0}));
    CHECK(norm({1e-300, 2e-300, 3e-300}, y) && near(y[1], 0.5));

    // results are always inside [0, 1]
    {
        std::vector<double> x;
        unsigned s = 7;
        for (int i = 0; i < 10000; ++i) { s = s * 1664525u + 1013904223u; x.push_back((s % 2000001) / 1000.0 - 1000.0); }
        CHECK(norm(x, y) && y.size() == x.size());
        bool in_range = true;
        for (double v : y) in_range = in_range && v >= 0.0 && v <= 1.0;
        CHECK(in_range);
    }

    // negative zero in the input must never produce a negative zero in the output
    CHECK(norm({0.0, -0.0, 5.0}, y) && !std::signbit(y[0]) && !std::signbit(y[1]));
    CHECK(norm({-0.0, 0.0, 5.0}, y) && !std::signbit(y[0]) && !std::signbit(y[1]));
    CHECK(norm({-0.0, -0.0}, y) && !std::signbit(y[0]) && !std::signbit(y[1]));
    CHECK(norm({3.0, -0.0, 0.0}, y) && !std::signbit(y[1]) && !std::signbit(y[2]));
    {
        double z = -1;
        CHECK(clamp_to_unit(-0.0, z) && z == 0.0 && !std::signbit(z));
    }

    // empty row is an error
    CHECK(!norm({}, y));

    // range overflow (cannot happen with valid input, but must not give inf/NaN output)
    {
        double big = std::numeric_limits<double>::max();
        CHECK(!norm({-big, big}, y));
    }

    // clamp_to_unit
    double out = -1;
    CHECK(clamp_to_unit(0.0, out) && out == 0.0);
    CHECK(clamp_to_unit(1.0, out) && out == 1.0);
    CHECK(clamp_to_unit(0.25, out) && out == 0.25);
    CHECK(clamp_to_unit(-1e-13, out) && out == 0.0);        // tiny excess -> boundary
    CHECK(clamp_to_unit(-1e-12, out) && out == 0.0);        // exactly at the tolerance
    CHECK(clamp_to_unit(1.0 + 1e-13, out) && out == 1.0);
    CHECK(clamp_to_unit(1.0 + 1e-12, out) && out == 1.0);
    CHECK(!clamp_to_unit(-1e-11, out));                     // larger distance = error
    CHECK(!clamp_to_unit(1.0 + 1e-11, out));
    CHECK(!clamp_to_unit(2.0, out));
    CHECK(!clamp_to_unit(std::nan(""), out));
    CHECK(!clamp_to_unit(std::numeric_limits<double>::infinity(), out));
    CHECK(!clamp_to_unit(-std::numeric_limits<double>::infinity(), out));

    if (failures == 0) std::puts("normalize tests: ok");
    else std::fprintf(stderr, "normalize tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
