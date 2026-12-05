// Unit tests for repair_window (outlier repair inside one window).
#include "processing.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

using V = std::vector<double>;
using M = std::vector<std::uint8_t>;

static V repair(const V& v, const M& m) {
    V out(v.size(), -99.0);
    repair_window(v.data(), m.data(), v.size(), out.data());
    return out;
}
static bool near_eq(const V& a, const V& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::fabs(a[i] - b[i]) > 1e-12) return false;
    return true;
}

// obviously-correct reference: scan outwards from every outlier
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

int main() {
    // example from the project text: two consecutive outliers
    CHECK(near_eq(repair({0.10, 0.90, 0.80, 0.40}, {0, 1, 1, 0}), {0.10, 0.25, 0.25, 0.40}));
    // no outliers: unchanged
    CHECK(near_eq(repair({0.1, 0.2, 0.3}, {0, 0, 0}), {0.1, 0.2, 0.3}));
    // single outlier in the middle: average of both neighbors
    CHECK(near_eq(repair({0.2, 0.9, 0.6}, {0, 1, 0}), {0.2, 0.4, 0.6}));
    // outlier at the left edge: only the right neighbor exists
    CHECK(near_eq(repair({0.9, 0.3, 0.5}, {1, 0, 0}), {0.3, 0.3, 0.5}));
    // outlier at the right edge: only the left neighbor exists
    CHECK(near_eq(repair({0.3, 0.5, 0.9}, {0, 0, 1}), {0.3, 0.5, 0.5}));
    // run of outliers at the left edge / right edge
    CHECK(near_eq(repair({0.9, 0.8, 0.7, 0.4, 0.5}, {1, 1, 1, 0, 0}), {0.4, 0.4, 0.4, 0.4, 0.5}));
    CHECK(near_eq(repair({0.4, 0.5, 0.7, 0.8, 0.9}, {0, 0, 1, 1, 1}), {0.4, 0.5, 0.5, 0.5, 0.5}));
    // long run in the middle: every outlier uses the SAME two original healthy neighbors
    CHECK(near_eq(repair({0.0, 1.0, 1.0, 1.0, 1.0, 0.5}, {0, 1, 1, 1, 1, 0}),
                  {0.0, 0.25, 0.25, 0.25, 0.25, 0.5}));
    // all samples are outliers: nothing healthy in the window -> zeros
    CHECK(near_eq(repair({0.3, 0.6, 0.9}, {1, 1, 1}), {0.0, 0.0, 0.0}));
    CHECK(near_eq(repair({0.7, 0.2}, {1, 1}), {0.0, 0.0}));
    // two-sample windows (smallest allowed W)
    CHECK(near_eq(repair({0.2, 0.9}, {0, 1}), {0.2, 0.2}));
    CHECK(near_eq(repair({0.9, 0.2}, {1, 0}), {0.2, 0.2}));
    CHECK(near_eq(repair({0.4, 0.9}, {0, 0}), {0.4, 0.9}));
    // alternating pattern
    CHECK(near_eq(repair({0.1, 0.9, 0.3, 0.9, 0.5}, {0, 1, 0, 1, 0}), {0.1, 0.2, 0.3, 0.4, 0.5}));
    // healthy samples are never touched, outliers' original values are ignored
    CHECK(near_eq(repair({0.5, 123.0, 0.5}, {0, 1, 0}), {0.5, 0.5, 0.5}));

    // random windows against the brute-force reference
    unsigned s = 99;
    auto rnd = [&]() { s = s * 1664525u + 1013904223u; return (s >> 8) % 1000; };
    for (int round = 0; round < 3000; ++round) {
        std::size_t W = 2 + rnd() % 40;
        unsigned density = rnd() % 100;
        V v(W);
        M m(W);
        for (std::size_t i = 0; i < W; ++i) {
            v[i] = rnd() / 1000.0;
            m[i] = (rnd() % 100 < density) ? 1 : 0;
        }
        CHECK(near_eq(repair(v, m), brute(v, m)));
    }
    // a large window
    {
        V v(44100); M m(44100, 0);
        for (std::size_t i = 0; i < v.size(); ++i) { v[i] = (i % 1000) / 1000.0; if (i % 777 < 5) m[i] = 1; }
        CHECK(near_eq(repair(v, m), brute(v, m)));
    }

    if (failures == 0) std::puts("repair tests: ok");
    else std::fprintf(stderr, "repair tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
