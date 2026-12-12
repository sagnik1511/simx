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
