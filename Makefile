CXX := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -Iinclude

TARGET := main

SRC := benchmark.cpp $(wildcard simx/src/*.cpp)

$(TARGET): $(SRC)
	$(CXX) $(CXXFLAGS) $(SRC) -o $(TARGET)

clean:
	rm -f $(TARGET)

run: $(TARGET)
	./$(TARGET)

.PHONY: clean run