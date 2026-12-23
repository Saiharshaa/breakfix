CXX ?= c++
OPT ?= -O2
WARN = -Wall -Wextra -Wshadow
FLAGS = -std=c++20 $(OPT) $(WARN) -pthread
CHECKED = -std=c++20 -O1 -g $(WARN) -pthread -fsanitize=address,undefined -fno-sanitize-recover=all
HEADERS = $(wildcard src/*.hpp) $(wildcard tests/*.hpp)

all: bin/breakfix bin/storm bin/storm-bugs bin/bench
checks: bin/session_test bin/parts_test bin/fuzz

# Everything, in a minute or two.
test: all checks
	./bin/session_test
	./bin/parts_test
	./bin/fuzz 10
	./bin/storm-bugs bugs
	./bin/storm run --runs 20000
	python3 tests/kill9.py 10

bin/breakfix: src/main.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) $< -o $@
bin/storm: src/storm.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) $< -o $@
bin/storm-bugs: src/storm.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) -DBREAKFIX_BUGS $< -o $@
bin/bench: src/bench.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) $< -o $@
bin/%: tests/%.cpp $(HEADERS) | bin
	$(CXX) $(CHECKED) $< -o $@
bin:
	mkdir -p bin

clean:
	rm -rf bin

.PHONY: all checks test clean
