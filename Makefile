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
PARTITION_CONFIG := simx/include/services/partitionConfig.hpp
SNAPSHOT_SRC := simx/services/partitionSnapshot.cpp
SNAPSHOT_HEADER := simx/include/services/partitionSnapshot.hpp
HISTORY_SRC := simx/services/sessionJournal.cpp
HISTORY_HEADER := simx/include/services/sessionJournal.hpp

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

.PHONY: matching-gateway run-matching-gateway-test
matching-gateway: matching-gateway.cpp $(SRC) $(GATEWAY_SRC) $(GATEWAY_HEADERS) $(PARTITION_CONFIG) $(SNAPSHOT_SRC) $(SNAPSHOT_HEADER) $(HISTORY_SRC) $(HISTORY_HEADER)
	@mkdir -p $(BIN_DIR)
	$(CXX) $(CXXFLAGS) -pthread $(filter %.cpp,$^) -o $(BIN_DIR)/$@

run-matching-gateway-test: matching-gateway order-transport
	python3 tests/matching_gateway.py "$(BIN_DIR)"

.PHONY: market-data-distributor run-market-data-test
market-data-distributor: market-data-distributor.cpp $(GATEWAY_SRC) $(GATEWAY_HEADERS) $(PARTITION_CONFIG)
	@mkdir -p $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $(filter %.cpp,$^) -o $(BIN_DIR)/$@

run-market-data-test: market-data-distributor matching-gateway order-transport
	python3 -B tests/market_data.py "$(BIN_DIR)"

.PHONY: benchmarks/full_partition run-full-partition-benchmark
benchmarks/full_partition: benchmarks/full_partition.cpp $(GATEWAY_SRC) $(GATEWAY_HEADERS)
	@mkdir -p $(BIN_DIR)/benchmarks
	$(CXX) $(CXXFLAGS) -pthread $(filter %.cpp,$^) -o $(BIN_DIR)/$@

run-full-partition-benchmark: benchmarks/full_partition matching-gateway order-transport market-data-distributor
	python3 -B benchmarks/full_partition.py "$(BIN_DIR)" $(BENCHMARK_ARGS)

.PHONY: partition-services run-partition-services-test
partition-services: matching-gateway order-transport market-data-distributor $(BIN_DIR)/libsimx_reference.so

$(BIN_DIR)/libsimx_reference.so: $(SNAPSHOT_SRC) $(SNAPSHOT_HEADER) simx/include/instrRegistry.hpp
	@mkdir -p $(BIN_DIR)
	$(CXX) $(CXXFLAGS) -fPIC -shared $(SNAPSHOT_SRC) -o $@

PYTHON ?= python3

run-partition-services-test: partition-services
	SIMX_BIN_DIR="$(abspath $(BIN_DIR))" sh tests/run_partition_services.sh "$(PYTHON)"

.PHONY: run-history-battle
run-history-battle: partition-services benchmarks/full_partition
	"$(PYTHON)" -B benchmarks/history_battle.py "$(BIN_DIR)" $(BENCHMARK_ARGS)
