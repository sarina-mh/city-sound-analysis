CXX := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude -MMD -MP
TARGET := os_project2
SOURCES := $(wildcard src/*.cpp)
OBJECTS := $(patsubst src/%.cpp,build/%.o,$(SOURCES))

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build:
	mkdir -p build

tests/test_protocol: tests/test_protocol.cpp build/protocol.o
	$(CXX) $(filter-out -MMD -MP,$(CXXFLAGS)) $^ -o $@

test: all tests/test_protocol
	@set -e; for t in tests/test_*.sh; do echo "== $$t"; sh $$t; done

clean:
	rm -rf build $(TARGET) tests/test_protocol

-include $(OBJECTS:.o=.d)
