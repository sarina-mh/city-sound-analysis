
CXX := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude
DEPFLAGS := -MMD -MP

TARGET := os_project2

# ==================================================
# Application
# ==================================================

SOURCES := $(wildcard src/*.cpp)
OBJECTS := $(patsubst src/%.cpp,build/%.o,$(SOURCES))

LIBOBJS := $(filter-out build/main.o,$(OBJECTS))

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

# ==================================================
# Compilation
# ==================================================

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

build:
	mkdir -p build

# ==================================================
# C++ Unit Tests
# ==================================================

TEST_NAMES := input normalize protocol stage1 stage2 repair stage3
TEST_BINS := $(addprefix build/test_,$(TEST_NAMES))

build/test_%: tests/test_%.cpp $(LIBOBJS) | build
	$(CXX) $(CXXFLAGS) $^ -o $@

# ==================================================
# OS Experiments
# ==================================================

EXPERIMENT_NAMES := exp1_fork_memory exp2_lost_eof exp3_big_reply
EXPERIMENT_BINS := $(addprefix experiments/,$(EXPERIMENT_NAMES))

experiments/%: experiments/%.cpp
	$(CXX) $(CXXFLAGS) $< -o $@

# ==================================================
# Run Tests
# ==================================================

test: all $(TEST_BINS) $(EXPERIMENT_BINS)
	@set -e; \
	for t in tests/test_*.sh; do \
		echo "== Running $$t"; \
		sh "$$t"; \
	done

# ==================================================
# Cleanup
# ==================================================

clean:
	rm -rf build $(TARGET) $(EXPERIMENT_BINS)

# ==================================================
# Header Dependencies
# ==================================================

-include $(OBJECTS:.o=.d)
