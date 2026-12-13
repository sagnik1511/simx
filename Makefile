.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

ifeq ($(origin CXX),default)
CXX := g++
endif
CXX ?= g++
INCLUDES := -I. -Isimx/include
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O2 -g
BIN_DIR ?= bin
PYTHON ?= python3

OBJ_DIR := $(BIN_DIR)/.obj
SIMULATORS := sims/sim sims/sim2 sims/sim3 sims/sim4
ENGINE_BENCHMARKS := benchmarks/depth benchmarks/warmup benchmarks/sweep_profile benchmarks/engine_battle
ENGINE_OBJECTS := $(patsubst %.cpp,$(OBJ_DIR)/%.o,$(wildcard simx/src/*.cpp))
GATEWAY_BENCHMARKS := benchmarks/gateway_latency benchmarks/full_partition benchmarks/paced_mixed
CHANNEL_OBJECT := $(OBJ_DIR)/simx/ipc/orderChannel.o
GATEWAY_OBJECTS := $(OBJ_DIR)/simx/ipc/orderGateway.o $(CHANNEL_OBJECT)

PROGRAMS := main test benchmark shm-test gateway-test order-transport order-transport-sharded matching-gateway \
	market-data-distributor $(SIMULATORS) $(ENGINE_BENCHMARKS) \
	$(GATEWAY_BENCHMARKS)
THREAD_PROGRAMS := matching-gateway order-transport-sharded gateway-test $(GATEWAY_BENCHMARKS)
RUN_TARGETS := $(addprefix run-,main test benchmark shm-test gateway-test order-transport \
	matching-gateway market-data-distributor $(SIMULATORS))

.PHONY: all clean FORCE partition-services $(PROGRAMS) $(RUN_TARGETS) run-gateway-benchmark \
	run-matching-gateway-test run-sharded-gateway-test run-market-data-test run-full-partition-benchmark \
	run-partition-services-test run-history-battle

all: partition-services

partition-services: matching-gateway order-transport market-data-distributor $(BIN_DIR)/libsimx_reference.so

# Keep the public Make target names and the corresponding executable locations.
$(PROGRAMS): %: $(BIN_DIR)/%

$(BIN_DIR)/main: $(ENGINE_OBJECTS) $(OBJ_DIR)/sims/legacy.o
$(BIN_DIR)/test: $(ENGINE_OBJECTS) $(OBJ_DIR)/tests/matching_engine.o
$(BIN_DIR)/benchmark: $(ENGINE_OBJECTS) $(OBJ_DIR)/benchmarks/engine.o
$(addprefix $(BIN_DIR)/,$(SIMULATORS) $(ENGINE_BENCHMARKS)): $(BIN_DIR)/%: $(ENGINE_OBJECTS) $(OBJ_DIR)/%.o

$(BIN_DIR)/shm-test: $(OBJ_DIR)/tests/order_channel.o $(CHANNEL_OBJECT)
$(BIN_DIR)/gateway-test: $(OBJ_DIR)/tests/order_gateway.thread.o $(GATEWAY_OBJECTS:.o=.thread.o)
$(BIN_DIR)/order-transport: $(OBJ_DIR)/apps/order-transport.o $(GATEWAY_OBJECTS)
$(BIN_DIR)/order-transport-sharded: $(OBJ_DIR)/apps/order-transport.sharded.o \
	$(OBJ_DIR)/simx/ipc/orderGateway.sharded.o $(CHANNEL_OBJECT)
$(BIN_DIR)/market-data-distributor: $(OBJ_DIR)/apps/market-data-distributor.o $(GATEWAY_OBJECTS)
$(BIN_DIR)/matching-gateway: $(OBJ_DIR)/apps/matching-gateway.thread.o $(ENGINE_OBJECTS:.o=.thread.o) \
	$(GATEWAY_OBJECTS:.o=.thread.o) $(OBJ_DIR)/simx/services/partitionSnapshot.thread.o \
	$(OBJ_DIR)/simx/services/sessionJournal.thread.o
$(addprefix $(BIN_DIR)/,$(GATEWAY_BENCHMARKS)): $(BIN_DIR)/%: \
	$(OBJ_DIR)/%.thread.o $(GATEWAY_OBJECTS:.o=.thread.o)

$(addprefix $(BIN_DIR)/,$(filter-out $(THREAD_PROGRAMS),$(PROGRAMS))):
	@mkdir -p "$(@D)"
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o "$@"

$(addprefix $(BIN_DIR)/,$(THREAD_PROGRAMS)):
	@mkdir -p "$(@D)"
	$(CXX) $(CXXFLAGS) -pthread $(LDFLAGS) $^ $(LDLIBS) -o "$@"

$(BIN_DIR)/libsimx_reference.so: $(OBJ_DIR)/simx/services/partitionSnapshot.pic.o
	@mkdir -p "$(@D)"
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -shared $^ $(LDLIBS) -o "$@"

# A changed compiler or flags invalidates existing objects in the selected bin directory.
quote = '$(subst ','"'"',$(1))'
$(OBJ_DIR)/flags: FORCE
	@mkdir -p "$(@D)"
	@set -e; tmp=$$(mktemp "$(@D)/flags.XXXXXX"); \
	trap 'rm -f "$$tmp"' EXIT; \
	printf '%s\n' $(call quote,$(CXX)) $(call quote,$(CPPFLAGS)) $(call quote,$(CXXFLAGS)) \
		$(call quote,$(LDFLAGS)) $(call quote,$(LDLIBS)) > "$$tmp"; \
	if ! cmp -s "$$tmp" "$@"; then mv "$$tmp" "$@"; fi

# Keep separate object variants for the threaded executables and the shared library.
$(OBJ_DIR)/%.o: %.cpp Makefile $(OBJ_DIR)/flags
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(INCLUDES) $(CXXFLAGS) -MMD -MP -c "$<" -o "$@"

$(OBJ_DIR)/%.thread.o: %.cpp Makefile $(OBJ_DIR)/flags
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(INCLUDES) $(CXXFLAGS) -pthread -MMD -MP -c "$<" -o "$@"

$(OBJ_DIR)/%.sharded.o: %.cpp Makefile $(OBJ_DIR)/flags
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(INCLUDES) $(CXXFLAGS) -pthread -DSIMX_SHARDED_ORDER_GATEWAY -MMD -MP -c "$<" -o "$@"

$(OBJ_DIR)/%.pic.o: %.cpp Makefile $(OBJ_DIR)/flags
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(INCLUDES) $(CXXFLAGS) -fPIC -MMD -MP -c "$<" -o "$@"

NATIVE_SOURCES := $(wildcard apps/*.cpp benchmarks/*.cpp sims/*.cpp tests/*.cpp \
	simx/src/*.cpp simx/ipc/*.cpp simx/services/*.cpp)
DEPS := $(patsubst %.cpp,$(OBJ_DIR)/%.d,$(NATIVE_SOURCES))
-include $(DEPS) $(DEPS:.d=.thread.d) $(DEPS:.d=.pic.d) $(DEPS:.d=.sharded.d)

$(RUN_TARGETS): run-%: %
	"$(BIN_DIR)/$*"

run-gateway-benchmark: benchmarks/gateway_latency
	"$(BIN_DIR)/benchmarks/gateway_latency"

run-matching-gateway-test: matching-gateway order-transport
	"$(PYTHON)" -B tests/matching_gateway.py "$(BIN_DIR)"

run-sharded-gateway-test: matching-gateway order-transport-sharded
	"$(PYTHON)" -B tests/matching_gateway.py "$(BIN_DIR)" --sharded

run-market-data-test: market-data-distributor matching-gateway order-transport
	"$(PYTHON)" -B tests/market_data.py "$(BIN_DIR)"

run-full-partition-benchmark: benchmarks/full_partition matching-gateway order-transport market-data-distributor
	"$(PYTHON)" -B benchmarks/full_partition.py "$(BIN_DIR)" $(BENCHMARK_ARGS)

run-partition-services-test: partition-services
	SIMX_BIN_DIR="$(abspath $(BIN_DIR))" sh tests/run_partition_services.sh "$(PYTHON)"

run-history-battle: partition-services benchmarks/full_partition
	"$(PYTHON)" -B benchmarks/history_battle.py "$(BIN_DIR)" $(BENCHMARK_ARGS)

clean:
	rm -rf "$(BIN_DIR)"
