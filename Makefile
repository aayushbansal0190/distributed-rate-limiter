# ratelimit — distributed rate limiter backed by kvstore.
# Same build shape as kvstore: one Makefile, no CMake.
#
# Targets:
#   make        -> build/limiterd (the rate limiter service)
#   make test   -> build & run every tests/test_*.cpp as its own binary
#   make bench  -> build/loadgen (load generator client)
#   make demo   -> 1 kvstore + 3 limiter nodes + loadgen, prints the benchmark table
#   make clean

CXX      := g++
# -pthread: limiterd serves a thread per connection, and the tests drive
# limiters from concurrent threads on purpose.
CXXFLAGS := -std=c++17 -Wall -Wextra -Werror -g -O2 -pthread
BUILD    ?= build

# The kvstore this limiter coordinates through lives in its own repo next
# door. The path contains spaces, so it is only ever used QUOTED inside
# recipes — never as a make prerequisite (make cannot escape spaces there).
KVSTORE_DIR := ../KV (redis)

# limiterd.cpp holds main(), so it's kept out of LIB_SRCS — test binaries
# link LIB_OBJS plus their own main.
SRCS     := $(wildcard src/*.cpp)
LIB_SRCS := $(filter-out src/limiterd.cpp, $(SRCS))
LIB_OBJS := $(patsubst src/%.cpp, $(BUILD)/%.o, $(LIB_SRCS))

TEST_SRCS := $(wildcard tests/test_*.cpp)
TEST_BINS := $(patsubst tests/%.cpp, $(BUILD)/%, $(TEST_SRCS))

all: $(BUILD)/limiterd

$(BUILD)/limiterd: $(BUILD)/limiterd.o $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/test_%: tests/test_%.cpp $(LIB_OBJS) | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $< $(LIB_OBJS)

# The load generator is a standalone CLIENT of limiterd: no limiter sources,
# its own main, threads allowed.
$(BUILD)/loadgen: bench/loadgen.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $<

bench: $(BUILD)/loadgen

# Build the kvstore next door — the integration tests and the demo fork a
# real server binary out of it.
kvstore:
	@$(MAKE) -C "$(KVSTORE_DIR)"

# Tests find the two server binaries via env vars (same convention as
# kvstore's own event-loop test).
test: all $(TEST_BINS) kvstore
	@for t in $(TEST_BINS); do \
	    KVSTORE_BIN="$(KVSTORE_DIR)/$(BUILD)/kvstore" \
	    LIMITERD_BIN=$(BUILD)/limiterd ./$$t || exit 1; done
	@echo "all tests passed"

demo: all $(BUILD)/loadgen kvstore
	@KVSTORE_BIN="$(KVSTORE_DIR)/$(BUILD)/kvstore" \
	 LIMITERD_BIN=$(BUILD)/limiterd \
	 LOADGEN_BIN=$(BUILD)/loadgen ./demo/demo.sh

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD) build-linux

# ---- Docker workflows (same convention as kvstore) ----
# kvstore's event loop is epoll — Linux-only — so anything that forks a real
# kvstore runs inside a Linux container. Both working trees are mounted;
# objects go to build-linux/, separate from the Mac's build/.
docker-test:
	docker run --rm -v "$(CURDIR)":/work -v "$(CURDIR)/$(KVSTORE_DIR)":/kvstore \
	    -w /work gcc:14 make BUILD=build-linux KVSTORE_DIR=/kvstore test

docker-demo:
	docker run --rm -v "$(CURDIR)":/work -v "$(CURDIR)/$(KVSTORE_DIR)":/kvstore \
	    -w /work gcc:14 make BUILD=build-linux KVSTORE_DIR=/kvstore demo

-include $(BUILD)/*.d

.PHONY: all test clean kvstore demo bench docker-test docker-demo
