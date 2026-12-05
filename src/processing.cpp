#include "processing.hpp"

#include <algorithm>
#include <cmath>

bool clamp_to_unit(double y, double& out) {
    if (!std::isfinite(y)) return false;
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
