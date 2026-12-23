CXX ?= c++
CXXFLAGS ?= -O2
FLAGS = -std=c++20 -Wall -Wextra -Wshadow -pthread $(CXXFLAGS)
HEADERS = $(wildcard src/*.hpp)

all: bin/storm bin/storm-bugs

bin/storm: src/storm.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) $< -o $@

bin/storm-bugs: src/storm.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) -DBREAKFIX_BUGS $< -o $@

bin:
	mkdir -p bin

clean:
	rm -rf bin

.PHONY: all clean
