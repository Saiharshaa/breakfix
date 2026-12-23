CXX ?= c++
OPT ?= -O2
WARN = -Wall -Wextra -Wshadow
FLAGS = -std=c++20 $(OPT) $(WARN) -pthread
CHECKED = -std=c++20 -O1 -g $(WARN) -pthread -fsanitize=address,undefined -fno-sanitize-recover=all
HEADERS = $(wildcard src/*.hpp) $(wildcard tests/*.hpp)

all: bin/breakfix bin/storm bin/storm-bugs bin/bench
checks: bin/session_test bin/parts_test bin/web_test bin/fuzz

# Everything, in a minute or two.
test: all checks
	./bin/session_test
	./bin/parts_test
	./bin/web_test
	./bin/fuzz 10
	./bin/storm-bugs bugs
	./bin/storm run --runs 20000
	python3 tests/kill9.py 10

# How many of the planted bugs would the official session tests have found without the simulator?
compare: bin/storm-bugs bin/session_test-bugs
	./bin/session_test-bugs
	./bin/storm-bugs bugs

bin/breakfix: src/main.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) $< -o $@
bin/storm: src/storm.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) $< -o $@
bin/storm-bugs: src/storm.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) -DBREAKFIX_BUGS $< -o $@
bin/bench: src/bench.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) $< -o $@
bin/session_test-bugs: tests/session_test.cpp $(HEADERS) | bin
	$(CXX) $(FLAGS) -DBREAKFIX_BUGS $< -o $@
bin/%: tests/%.cpp $(HEADERS) | bin
	$(CXX) $(CHECKED) $< -o $@
bin:
	mkdir -p bin

# The simulator for the browser. Needs Emscripten: https://emscripten.org
# It gets a megabyte of stack. Emscripten gives 64 KB unless told otherwise, and running out of that goes unnoticed.
WEB = bf_bugs bf_plan_of bf_open bf_run_to bf_run_all bf_look bf_search bf_shrink bf_fingerprint bf_answers
comma = ,
empty =
space = $(empty) $(empty)
web: src/web.cpp $(HEADERS)
	em++ -std=c++20 -O2 -DBREAKFIX_BUGS -fno-exceptions -fno-rtti $< -o web/breakfix.js \
	  -sMODULARIZE -sEXPORT_ES6 -sSINGLE_FILE -sALLOW_MEMORY_GROWTH -sENVIRONMENT=web,worker,node -sSTACK_SIZE=1048576 \
	  -sEXPORTED_FUNCTIONS=$(subst $(space),$(comma),$(addprefix _,$(WEB))) -sEXPORTED_RUNTIME_METHODS=cwrap

# The page on this machine, once web/breakfix.js is there: http://localhost:8123
show:
	@test -f web/breakfix.js || { echo "web/breakfix.js isn't there yet: run make web first"; exit 1; }
	@if nc -z 127.0.0.1 8123 2>/dev/null; then echo "The page is already up: http://localhost:8123"; \
	else cd web && python3 -m http.server 8123 --bind 127.0.0.1; fi

clean:
	rm -rf bin web/breakfix.js

.PHONY: all checks test compare web show clean
