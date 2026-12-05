
CXX := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude
DEPFLAGS := -MMD -MP

TARGET := os_project2

# --------------------------------------------------
# Application sources (exclude test files)
# --------------------------------------------------

SOURCES := $(filter-out src/test_%.cpp,$(wildcard src/*.cpp))
OBJECTS := $(patsubst src/%.cpp,build/%.o,$(SOURCES))

# Shared implementation objects (exclude main)
LIBOBJS := $(filter-out build/main.o,$(OBJECTS))

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

# --------------------------------------------------
# Compilation
# --------------------------------------------------

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

build:
	mkdir -p build

# --------------------------------------------------
# Tests
# --------------------------------------------------

TEST_NAMES := normalize protocol stage2
TEST_BINS := $(addprefix build/test_,$(TEST_NAMES))

build/test_%: src/test_%.cpp $(LIBOBJS) | build
	$(CXX) $(CXXFLAGS) $^ -o $@

test: all $(TEST_BINS)
	@set -e; \
	for t in $(TEST_BINS); do \
		echo "== Running $$t"; \
		./$$t; \
	done
	@set -e; \
	for t in tests/test_*.sh; do \
		echo "== Running $$t"; \
		sh "$$t"; \
	done

# --------------------------------------------------
# Cleanup
# --------------------------------------------------

clean:
	rm -rf build $(TARGET) $(TEST_BINS)

# --------------------------------------------------
# Header dependencies
# --------------------------------------------------

-include $(OBJECTS:.o=.d)

