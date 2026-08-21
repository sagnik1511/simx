CXX := g++

CXXFLAGS := -std=c++17 -Wall -Wextra -O2 -Iinclude

SRC := $(wildcard simx/src/*.cpp)

BIN_DIR := bin


.PHONY: clean


# ------------------------------------------------------------
# Generic build
#
# make test
# make benchmark
# make sim
#
# test.cpp      -> bin/test
# benchmark.cpp -> bin/benchmark
# sim.cpp       -> bin/sim
# ------------------------------------------------------------

%: %.cpp $(SRC)
	@mkdir -p $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $(SRC) $< -o $(BIN_DIR)/$@


# ------------------------------------------------------------
# Generic run
#
# make run-test
# make run-benchmark
# make run-sim
# ------------------------------------------------------------

run-%: %
	./$(BIN_DIR)/$*


# ------------------------------------------------------------
# Clean
# ------------------------------------------------------------

clean:
	rm -rf $(BIN_DIR)