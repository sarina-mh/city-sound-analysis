#include "pipeline.hpp"
#include "stages.hpp"

#include <csignal>
#include <cstddef>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

#define DEFAULT_WINDOW_SIZE 44100
#define DEFAULT_WORKER_LIMIT 4
#define MIN_WINDOW_SIZE 2
#define MAX_WINDOW_SIZE 44100
#define MIN_WORKER_LIMIT 1
#define MAX_WORKER_LIMIT 4

// Accepts only a non-empty string of ASCII digits ('+', '-', '.', spaces, letters are all rejected) whose value is in [minValue, maxValue].
bool parseStrictInt(const std::string& text, unsigned long minValue,
                    unsigned long maxValue, unsigned long& out) {
    if (text.empty()) return false;
    unsigned long value = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        value = value * 10 + static_cast<unsigned long>(ch - '0');
        if (value > maxValue) return false;
    }
    if (value < minValue) return false;
    out = value;
    return true;
}

// Fills inputPath / windowSize / workerLimit, or throws std::invalid_argument.
void readCLI(int argc, char* argv[], std::string& inputPath,
             std::size_t& windowSize, unsigned& workerLimit) {
    if (argc < 2 || argc > 4) {
        throw std::invalid_argument("expected 1 to 3 arguments");
    }

    inputPath = argv[1];
    if (inputPath.empty()) {
        throw std::invalid_argument("input path must not be empty");
    }

    unsigned long value = 0;
    if (argc >= 3) {
        if (!parseStrictInt(argv[2], MIN_WINDOW_SIZE, MAX_WINDOW_SIZE, value)) {
            throw std::invalid_argument("window size must be a decimal integer between 2 and 44100");
        }
        windowSize = static_cast<std::size_t>(value);
    }
    if (argc >= 4) {
        if (!parseStrictInt(argv[3], MIN_WORKER_LIMIT, MAX_WORKER_LIMIT, value)) {
            throw std::invalid_argument("worker limit must be a decimal integer between 1 and 4");
        }
        workerLimit = static_cast<unsigned>(value);
    }
}

int main(int argc, char* argv[]) {
    std::string inputPath;
    std::size_t windowSize = DEFAULT_WINDOW_SIZE;
    unsigned workerLimit = DEFAULT_WORKER_LIMIT;

    try {
        readCLI(argc, argv, inputPath, windowSize, workerLimit);
    } catch (const std::invalid_argument& e) {
        std::cerr << "error: " << e.what() << "\n"
                  << "Usage: " << argv[0]
                  << " <input_path> [window_size] [worker_limit]\n";
        return 1;
    }

    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGXFSZ, SIG_IGN);

    try {
        return run_pipeline(inputPath, windowSize, workerLimit);
    } catch (const std::exception& e) {
        std::cerr << "error: unexpected failure: " << e.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "error: unexpected failure\n";
        return 1;
    }
}
