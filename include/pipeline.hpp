#pragma once

#include <cstddef>
#include <string>

int run_pipeline(const std::string& input_path, std::size_t window_size, unsigned worker_limit);
