// The functions the web page uses, called the way the page calls them.
#define BREAKFIX_BUGS
#include "../src/web.cpp"

#include <fstream>

#include "check.hpp"

namespace {
bool has(const char* json, const std::string& what) { return std::string(json).find(what) != std::string::npos; }
const std::string QUIET = "7.2.3000000000.60000000000.1500000000.300000000.60000000";
}

TEST("a quiet world trades, and everyone agrees") {
  CHECK(bf_open(QUIET.c_str(), 0));
  bf_run_to(30'000);
  std::string a = bf_look(0);
  CHECK(has(a.c_str(), "\"now\":30000.000") && has(a.c_str(), "\"wrong\":\"\"") && has(a.c_str(), "Logon"));
  bf_run_all();
  CHECK(has(bf_look(0), "\"over\":true") && has(bf_look(0), "\"wrong\":\"\"") && has(bf_look(0), "\"settled\":true"));
}
TEST("going back in time gives the same past") {
  std::string first, second;
  for (std::string* s : {&first, &second}) {
    CHECK(bf_open((QUIET + "~unplug.9000000000.1.5000000000.0").c_str(), 0));
    for (int t = 0; t <= 20'000; t += s == &first ? 16 : 5000) bf_run_to(t);
    bf_run_to(20'000);
    *s = bf_look(0);
  }
  CHECK(first == second && has(first.c_str(), "the cable is pulled out for 5.0 s"));
}
TEST("a fault that's added later doesn't change what came before it") {
  CHECK(bf_open(QUIET.c_str(), 0));
  bf_run_to(10'000);
  std::string before = bf_look(0);
  CHECK(bf_open((QUIET + "~crash.10000001000.0.3000000000.4").c_str(), 0));
  bf_run_to(10'000);
  CHECK(before == bf_look(0));
  bf_run_all();
  CHECK(has(bf_look(0), "\"wrong\":\"\""));
}
TEST("a planted bug is found, made small, and replayed; without the bug the same storm is harmless") {
  std::string found = bf_search(1, 2000, int(Bug::sends_before_disk));
  CHECK(!has(found.c_str(), "\"wrong\":\"\""));
  double seed = std::stod(found.substr(found.find("\"seed\":") + 7));
  std::string small = bf_shrink(seed, int(Bug::sends_before_disk));
  std::string text = small.substr(small.rfind("\"text\":\"") + 8);
  text = text.substr(0, text.find('"'));
  CHECK(bf_open(text.c_str(), int(Bug::sends_before_disk)));
  bf_run_all();
  CHECK(!has(bf_look(0), "\"wrong\":\"\""));
  CHECK(bf_open(text.c_str(), 0));
  bf_run_all();
  CHECK(has(bf_look(0), "\"wrong\":\"\""));
}
TEST("a run in which they never stop is cut short") {
  const int bug_number = int(Bug::drops_resent);
  CHECK(has(bf_search(1, 10, bug_number), "busy for ever"));
  CHECK(bf_open(Plan::from(1).text().c_str(), bug_number));
  bf_run_all();
  std::string a = bf_look(0);
  CHECK(has(a.c_str(), "busy for ever") && !has(a.c_str(), "\"more\":0") && a.size() < 40'000);
  CHECK(bf_open(Plan::from(1).text().c_str(), 0));
  bf_run_all();
  CHECK(has(bf_look(0), "\"more\":0") && has(bf_look(0), "\"wrong\":\"\""));
}
TEST("nonsense is refused") {
  CHECK(!bf_open("hello", 0) && !bf_open(QUIET.c_str(), 99) && !bf_open("", 0));
  CHECK(has(bf_bugs(), "sends_before_disk") && has(bf_plan_of(3), "\"faults\":["));
}

// "web_test answers 100" prints the number that the WebAssembly build has to print as well: see bf_answers.
int main(int argc, char** argv) {
  if (argc > 2 && std::string(argv[1]) == "answers") return std::printf("answers %s\n", bf_answers(std::atoi(argv[2]))), 0;
  return run_tests();
}
