#pragma once

#include <string>
#include <vector>

constexpr double kUnitTolerance = 1e-12;

bool clamp_to_unit(double y, double& out);

bool normalize_minmax(const std::vector<double>& x, std::vector<double>& y, std::string& err);
