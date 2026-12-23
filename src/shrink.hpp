// Takes a storm that broke something and looks for the smallest one that still does.
// Twelve faults and four clients are hard to think about. One fault and one client usually explain themselves.
#pragma once
#include <cstdlib>

#include "sim.hpp"

namespace bf {

class Shrinker {
 public:
  Plan best;
  std::string wrong;
  int tries = 0;

  explicit Shrinker(Plan p, int budget = 4000) : best(std::move(p)), limit(budget) {
    size = ~0ull;
    attempt(best);
  }

  // Makes one round of changes. False once nothing gets any smaller.
  bool round() {
    u64 before = size;
    // Leave out half of the faults, then a quarter, and so on down to one at a time. (Delta debugging: Zeller, 1999.)
    for (std::size_t n = best.faults.size(); n > 0; n /= 2)
      for (std::size_t from = 0; from < best.faults.size();) {
        bool gone = change([&](Plan& p) {
          auto a = p.faults.begin() + long(from);
          p.faults.erase(a, a + long(std::min(n, p.faults.size() - from)));
        });
        if (!gone) from += n;
      }
    for (int n = 1; n < best.clients; ++n) change([&](Plan& p) { p.clients = n; });
    for (i64 k : {2, 4})  // everything happens in half the time, or in three quarters of it
      while (change([&](Plan& p) {
        p.storm -= p.storm / k;
        for (auto& f : p.faults) f.at -= f.at / k;
      })) {}
    while (change([](Plan& p) { p.pace *= 2; })) {}  // fewer orders
    for (std::size_t i = 0; i < best.faults.size(); ++i)
      while (std::abs(best.faults[i].size) > SEC && change([&](Plan& p) { p.faults[i].size /= 2; })) {}
    change([](Plan&) {});  // the same storm with other luck may need fewer messages
    return size < before && tries < limit;
  }

 private:
  int limit;
  u64 size;  // of the best so far: first the faults count, then the clients, then the messages

  // Tries a change. Whether it still breaks can be a matter of luck, so give each change several throws of the dice.
  template <class F>
  bool change(F&& f) {
    Plan p = best;
    f(p);
    if (attempt(p)) return true;
    for (int i = 0; i < 40 && tries < limit; ++i) {
      p.seed = mix(p.seed, 1);
      for (auto& x : p.faults) x.dice = mix(x.dice, 1);
      if (attempt(p)) return true;
    }
    return false;
  }
  bool attempt(const Plan& p) {
    if (++tries > limit) return false;
    World w(p);
    if (w.run()) return false;
    // u64 before multiplying: a browser counts sizes in 32 bits, where five faults times a billion wraps round to less than four
    u64 s = u64(p.faults.size()) * 1'000'000'000 + u64(p.clients) * 100'000'000 + w.stats.messages * 1000 + u64(p.storm / SEC);
    if (s >= size) return false;
    size = s;
    best = p;
    wrong = w.wrong;
    return true;
  }
};

}  // namespace bf
