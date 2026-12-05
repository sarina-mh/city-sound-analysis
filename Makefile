
CXX := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude
DEPFLAGS := -MMD -MP

TARGET := os_project2

SOURCES := $(filter-out src/test_%.cpp,$(wildcard src/*.cpp))
OBJECTS := $(patsubst src/%.cpp,build/%.o,$(SOURCES))

LIBOBJS := $(filter-out build/main.o,$(OBJECTS))

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@


build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

build:
	mkdir -p build


TEST_NAMES := normalize protocol stage2 repair stage3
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

clean:
	rm -rf build $(TARGET) $(TEST_BINS)

-include $(OBJECTS:.o=.d)

