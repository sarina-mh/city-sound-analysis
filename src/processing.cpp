#include "processing.hpp"

#include <algorithm>
#include <cmath>

bool clamp_to_unit(double y, double& out) {
    if (!std::isfinite(y)) return false;
    if (y == 0.0) {
        out = 0.0;
        return true;
    }
    if (y < 0.0) {
        if (y < -kUnitTolerance) return false;
        out = 0.0;
        return true;
    }
    if (y > 1.0) {
        if (y > 1.0 + kUnitTolerance) return false;
        out = 1.0;
        return true;
    }
    out = y;
    return true;
}

bool normalize_minmax(const std::vector<double>& x, std::vector<double>& y, std::string& err) {
    if (x.empty()) {
        err = "cannot normalize an empty row";
        return false;
    }
    auto mm = std::minmax_element(x.begin(), x.end());
    const double a = *mm.first;
    const double b = *mm.second;
    y.assign(x.size(), 0.0);
    if (a == b) return true;

    const double range = b - a;
    if (!std::isfinite(range) || range <= 0.0) {
        err = "invalid value range";
        return false;
    }
    for (std::size_t i = 0; i < x.size(); ++i) {
        double v = (x[i] - a) / range;
        if (!clamp_to_unit(v, y[i])) {
            err = "normalized value out of range at index " + std::to_string(i);
            return false;
        }
    }
    return true;
}

void repair_window(const double* values, const std::uint8_t* mask, std::size_t W, double* out) {
    std::vector<std::ptrdiff_t> left(W), right(W);
    std::ptrdiff_t last = -1;
    for (std::size_t i = 0; i < W; ++i) {
        if (mask[i] == 0) last = static_cast<std::ptrdiff_t>(i);
        left[i] = last;
    }
    last = -1;
    for (std::size_t i = W; i-- > 0;) {
        if (mask[i] == 0) last = static_cast<std::ptrdiff_t>(i);
        right[i] = last;
    }
    for (std::size_t i = 0; i < W; ++i) {
        if (mask[i] == 0) {
            out[i] = values[i];
        } else if (left[i] >= 0 && right[i] >= 0) {
            out[i] = (values[left[i]] + values[right[i]]) / 2.0;
        } else if (left[i] >= 0) {
            out[i] = values[left[i]];
        } else if (right[i] >= 0) {
            out[i] = values[right[i]];
        } else {
            out[i] = 0.0;
        }
    }
}
