#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Allowed rounding excess when a normalized value falls outside [0, 1].
constexpr double kUnitTolerance = 1e-12;

// Brings y into [0, 1]. A value outside the range by at most kUnitTolerance is moved to the nearest boundary;
bool clamp_to_unit(double y, double& out);

// Min-Max normalization of a whole row.
bool normalize_minmax(const std::vector<double>& x, std::vector<double>& y, std::string& err);

// Outlier repair inside one window of W samples (normalized values + mask,
// 1 = outlier). 
void repair_window(const double* values, const std::uint8_t* mask, std::size_t W, double* out);
