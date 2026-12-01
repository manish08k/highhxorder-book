CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O3 -march=native -DNDEBUG -Wall -Wextra -fno-plt
all: gen bench test
gen: src/gen.cpp src/*.hpp
	$(CXX) $(CXXFLAGS) -o $@ $<
bench: src/bench.cpp src/*.hpp
	$(CXX) $(CXXFLAGS) -o $@ $<
test: src/test.cpp src/*.hpp
	$(CXX) $(CXXFLAGS) -O1 -g -fsanitize=address,undefined -o $@ $<
clean:
	rm -f gen bench test ab
ab: src/ab.cpp src/*.hpp
	$(CXX) $(CXXFLAGS) -o $@ $<
