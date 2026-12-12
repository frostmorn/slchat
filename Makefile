# slchat - build, test and clean.   `make help` lists the targets.

CXX      ?= g++
CXXFLAGS ?= -O2

BUILD := build
BIN   := slchat

# Sources, see the layers in README.md.  The client is LIB plus the terminal UI and main(); the
# unit tests link LIB alone, so they need no ncurses and exercise exactly the client's code.
APP_SRCS  := src/app/main.cpp src/app/ui.cpp
LIB_SRCS  := $(filter-out $(APP_SRCS),$(wildcard src/*/*.cpp))
TEST_SRCS := $(wildcard tests/unit/*.cpp)

override CXXFLAGS += -std=c++11 -Wall -Wextra -Wno-unused-parameter -Isrc -MMD -MP

LIB_OBJS  := $(LIB_SRCS:%.cpp=$(BUILD)/%.o)
APP_OBJS  := $(APP_SRCS:%.cpp=$(BUILD)/%.o)
TEST_OBJS := $(TEST_SRCS:%.cpp=$(BUILD)/%.o)
TESTS     := $(BUILD)/unit-tests

E2E := $(wildcard tests/e2e/test_*.py)

.DEFAULT_GOAL := build
.PHONY: all build tests unit e2e check coverage clean help

all: build

build: $(BIN)

$(BIN): $(APP_OBJS) $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $^ -lcurl -lncurses $(LDLIBS) -o $@

# The test binary does not need ncurses: it does not link main.cpp.
$(TESTS): $(TEST_OBJS) $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $^ -lcurl $(LDLIBS) -o $@

# (the directory is made here rather than as a prerequisite: `build` is also a target name)
$(BUILD)/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# Everything: unit tests, then the end-to-end tests against the real client.
tests: unit e2e

unit: $(TESTS)
	./$(TESTS)

e2e: $(BIN)
	@set -e; for t in $(E2E); do \
	    echo "== $$t"; \
	    SLCHAT=./$(BIN) PYTHONDONTWRITEBYTECODE=1 python3 $$t -q; \
	done

# The layers (base < proto < session < app) may only include downwards.
check:
	python3 tools/check_layers.py

# Line coverage of the sources by all tests: instrumented build in build/cov, then a per-file summary.
# Ask for the unreached lines of one file with:  python3 tools/coverage.py build/cov FILE
coverage:
	rm -rf $(BUILD)/cov
	$(MAKE) BUILD=$(BUILD)/cov BIN=$(BUILD)/cov/$(BIN) CXXFLAGS='-O0 --coverage' LDFLAGS=--coverage tests
	python3 tools/coverage.py $(BUILD)/cov

clean:
	rm -rf $(BUILD) $(BIN) __pycache__

help:
	@echo "make [build]   build ./$(BIN) (default)"
	@echo "make tests     run unit tests and end-to-end tests"
	@echo "make unit      run unit tests only (no network, no grid)"
	@echo "make e2e       run end-to-end tests (fake grid) against ./$(BIN)"
	@echo "make check     check that the source layers only depend downwards"
	@echo "make coverage  line coverage of the sources by all tests"
	@echo "make clean     remove build products"
	@echo "variables: CXX, CXXFLAGS (default -O2), e.g. make CXXFLAGS='-O0 -g'"

-include $(LIB_OBJS:.o=.d) $(APP_OBJS:.o=.d) $(TEST_OBJS:.o=.d)
