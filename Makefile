CXX := g++

CXXFLAGS := -std=c++17 -Wall -Wextra -O2 -I. -Isimx/include -g

SRC := $(wildcard simx/src/*.cpp)

BIN_DIR := bin


.PHONY: clean


# ------------------------------------------------------------
# Generic build
#
# Root source:
#   make benchmark
#   benchmark.cpp -> bin/benchmark
#
# Nested source:
#   make sims/sim
#   sims/sim.cpp -> bin/sims/sim
#
# The target path is preserved under bin/
# ------------------------------------------------------------

%: %.cpp $(SRC)
	@mkdir -p $(BIN_DIR)/$(dir $@)
	$(CXX) $(CXXFLAGS) $(SRC) $< -o $(BIN_DIR)/$@


# ------------------------------------------------------------
# Clean
# ------------------------------------------------------------

clean:
	rm -rf $(BIN_DIR)


# ------------------------------------------------------------
# Generic run
#
# make run-test
# make run-benchmark
# make run-sims/sim
# ------------------------------------------------------------

RUN_TARGETS := $(patsubst %.cpp,run-%,$(wildcard *.cpp sims/*.cpp))

.PHONY: $(RUN_TARGETS)
$(RUN_TARGETS): run-%: %
	$(BIN_DIR)/$*

# Order transport is built independently of the matching engine.
.PHONY: shm-test
shm-test: shm-test.cpp simx/ipc/orderChannel.cpp simx/include/ipc/orderChannel.hpp
	@mkdir -p $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $(filter %.cpp,$^) -o $(BIN_DIR)/$@

GATEWAY_SRC := simx/ipc/orderGateway.cpp simx/ipc/orderChannel.cpp
GATEWAY_HEADERS := simx/include/ipc/orderGateway.hpp simx/include/ipc/orderChannel.hpp

.PHONY: order-transport gateway-test
order-transport gateway-test: %: %.cpp $(GATEWAY_SRC) $(GATEWAY_HEADERS)
	@mkdir -p $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $(filter %.cpp,$^) -o $(BIN_DIR)/$@

.PHONY: benchmarks/gateway_latency run-gateway-benchmark
benchmarks/gateway_latency: benchmarks/gateway_latency.cpp $(GATEWAY_SRC) $(GATEWAY_HEADERS)
	@mkdir -p $(BIN_DIR)/benchmarks
	$(CXX) $(CXXFLAGS) -pthread $(filter %.cpp,$^) -o $(BIN_DIR)/$@

run-gateway-benchmark: benchmarks/gateway_latency
	$(BIN_DIR)/benchmarks/gateway_latency
