#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Allowed rounding excess when a normalized value falls outside [0, 1].
constexpr double kUnitTolerance = 1e-12;

bool clamp_to_unit(double y, double& out);

bool normalize_minmax(const std::vector<double>& x, std::vector<double>& y, std::string& err);

void repair_window(const double* values, const std::uint8_t* mask, std::size_t W, double* out);
