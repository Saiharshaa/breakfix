// The smallest test framework that says which test failed, and where.
#pragma once
#include <cstdio>
#include <string>
#include <vector>

struct Test {
  const char* name;
  void (*run)();
};
inline std::vector<Test>& all_tests() {
  static std::vector<Test> t;
  return t;
}
inline int failures = 0;
inline const char* current = "";

#define JOIN2(a, b) a##b
#define JOIN(a, b) JOIN2(a, b)
#define TEST(name)                                                                         \
  static void JOIN(test_, __LINE__)();                                                     \
  static const bool JOIN(added_, __LINE__) = (all_tests().push_back({name, JOIN(test_, __LINE__)}), true); \
  static void JOIN(test_, __LINE__)()
#define CHECK(...)                                                                         \
  do {                                                                                     \
    if (!(__VA_ARGS__)) ++failures, std::printf("FAILED  %s\n        %s:%d  %s\n", current, __FILE__, __LINE__, #__VA_ARGS__); \
  } while (0)

inline int run_tests() {
  for (auto& t : all_tests()) current = t.name, t.run();
  std::printf("%zu tests, %d failed\n", all_tests().size(), failures);
  return failures ? 1 : 0;
}
