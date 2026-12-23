// storm: attacks the exchange with simulated disasters, and tells you what broke.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>

#include "shrink.hpp"
#include "story.hpp"

using namespace bf;

namespace {

const char* USAGE = R"(storm run [--runs 10000] [--from 1] [--minutes M] [--threads N]
    Run many storms. Every one is different, and every one can be repeated from its number.
storm replay SEED [--client N] [--last 60]
    Tell the story of one storm, message by message. SEED can also be a plan that shrink printed.
storm shrink SEED
    Find a much smaller storm that still goes wrong.
storm bugs [--limit 20000]
    Plant every known mistake, one at a time, and count the storms until it's noticed. Needs bin/storm-bugs.

replay and shrink also take --bug NAME in bin/storm-bugs.
)";

struct Args {
  std::map<std::string, std::string> named;
  std::vector<std::string> plain;
  Args(int argc, char** argv) {
    for (int i = 2; i < argc; ++i) {
      std::string a = argv[i];
      if (a.rfind("--", 0) == 0 && i + 1 < argc) named[a.substr(2)] = argv[++i];
      else plain.push_back(a);
    }
  }
  u64 num(const char* name, u64 otherwise) const {
    auto i = named.find(name);
    u64 v = otherwise;
    if (i != named.end() && !read_uint(i->second, v)) std::fprintf(stderr, "--%s needs a number\n", name), std::exit(2);
    return v;
  }
};

std::string who(int n) { return n < 0 ? "?" : n == 0 ? "exchange" : "T" + std::to_string(n); }

void print_plan(const Plan& p) {
  std::printf("%d client%s, %.1f s, %zu fault%s\n", p.clients, p.clients == 1 ? "" : "s", double(p.storm) / SEC, p.faults.size(), p.faults.size() == 1 ? "" : "s");
  for (auto& f : p.faults) {
    std::printf("  %8.3f  %-9s %s", double(f.at) / SEC, FAULT_NAMES[f.kind], f.kind == Fault::stranger ? "exchange" : who(std::min(f.who, p.clients)).c_str());
    if (f.size) std::printf("  %.1f s", double(f.size) / SEC);
    std::puts("");
  }
}

void tell(const Plan& p, int client, std::size_t last) {
  std::vector<Note> notes;
  World w(p);
  w.notes = &notes;
  bool ok = w.run();
  std::vector<std::string> lines;
  for (auto& n : notes) {
    if (client >= 0 && n.kind == Note::message && n.from != client && n.to != client) continue;
    char line[600];
    if (n.kind == Note::message) {
      Msg m;
      parse(n.text, m);
      const char* fate = n.fate == Note::lost ? "  << LOST" : n.fate == Note::damaged ? "  << DAMAGED" : "";
      std::snprintf(line, sizeof line, "%9.4f  %-8s -> %-8s  %4u  %-15s  %s%s", double(n.at) / SEC, who(n.from).c_str(), who(n.to).c_str(), m.seq, type_name(m.type), describe(m).c_str(), fate);
    } else {
      std::snprintf(line, sizeof line, "%9.4f  %-8s ** %s", double(n.at) / SEC, who(n.from).c_str(), n.text.c_str());
    }
    lines.push_back(line);
  }
  std::size_t extra = lines.size() > last ? lines.size() - last : 0, first = w.endless ? 0 : extra;  // endless runs repeat themselves
  if (first) std::printf("(%zu earlier lines left out, see --last)\n", extra);
  for (std::size_t i = first; i < first + lines.size() - extra; ++i) std::puts(lines[i].c_str());
  if (extra && w.endless) std::printf("(%zu more like these)\n", extra);
  if (ok) std::printf("\nNothing was lost: %llu orders, %llu trades, %llu messages.\n", (unsigned long long)w.stats.orders, (unsigned long long)w.stats.trades, (unsigned long long)w.stats.messages);
  else std::printf("\nBROKEN: %s%s%s\n", w.wrong.c_str(), w.detail.empty() ? "" : ". ", w.detail.c_str());
}

int run(const Args& a) {
  u64 from = a.num("from", 1), runs = a.num("runs", a.named.count("minutes") ? ~0ull >> 1 : 10'000), minutes = a.num("minutes", 0);
  unsigned threads = unsigned(a.num("threads", std::max(1u, std::thread::hardware_concurrency() - 2)));
  auto start = std::chrono::steady_clock::now();
  auto secs = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  std::atomic<u64> next{from};
  std::mutex lock;
  Stats all;
  u64 print = 0;  // depends on every run, but not on the order they finished in
  std::map<std::string, std::vector<u64>> broken;
  std::vector<std::thread> crew;
  for (unsigned i = 0; i < threads; ++i)
    crew.emplace_back([&] {
      Stats mine;
      u64 mark = 0;
      while (!minutes || secs() < double(minutes) * 60) {
        u64 seed = next++;
        if (seed - from >= runs) break;
        World w(Plan::from(seed));
        if (!w.run()) {
          std::lock_guard hold(lock);
          broken[w.wrong].push_back(seed);
        }
        mark += w.fingerprint();
        mine += w.stats;
      }
      std::lock_guard hold(lock);
      all += mine;
      print += mark;
    });
  for (auto& t : crew) t.join();

  double t = secs();
  auto n = [](u64 v) { return (unsigned long long)v; };
  std::printf("%llu storms in %.1f s, %.0f a second\n", n(all.runs), t, double(all.runs) / t);
  std::printf("%llu orders, %llu trades, %llu messages, %llu of them sent again\n", n(all.orders), n(all.trades), n(all.messages), n(all.resent));
  std::printf("%llu faults:", n(all.all_faults()));
  for (int i = 0; i < Fault::COUNT; ++i) std::printf(" %llu %s%s", n(all.faults[i]), FAULT_NAMES[i], i + 1 < Fault::COUNT ? "," : "\n");
  std::printf("%llu recoveries from a journal, %llu refusals to start with a damaged one\n", n(all.recoveries), n(all.refusals));
  std::printf("fingerprint %016llx\n", n(print));
  if (broken.empty()) return std::puts("nothing broke"), 0;
  for (auto& [why, seeds] : broken) {
    std::printf("BROKEN %zu times: %s. Seeds", seeds.size(), why.c_str());
    std::sort(seeds.begin(), seeds.end());
    for (std::size_t i = 0; i < seeds.size() && i < 5; ++i) std::printf(" %llu", n(seeds[i]));
    std::puts("");
  }
  return 1;
}

int shrink(const Plan& plan) {
  Shrinker s(plan);
  if (s.wrong.empty()) return std::puts("This storm doesn't break anything."), 1;
  std::printf("Before: ");
  print_plan(plan);
  while (s.round()) {}
  std::printf("\nAfter %d tries: ", s.tries);
  print_plan(s.best);
  std::puts("");
  tell(s.best, -1, 60);
  std::printf("\nTo see it again: storm replay %s\n", s.best.text().c_str());
  return 0;
}

int bugs(const Args& a) {
#ifdef BREAKFIX_BUGS
  u64 limit = a.num("limit", 20'000);
  std::atomic<int> next{1};
  std::mutex lock;
  std::map<int, std::string> lines;
  std::atomic<int> missed{0};
  std::vector<std::thread> crew;
  for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency() - 2); ++i)
    crew.emplace_back([&] {
      for (int b; (b = next++) < int(Bug::COUNT);) {
        planted = Bug(b);
        u64 seed = 1;
        std::string how;
        for (; seed <= limit; ++seed) {
          World w(Plan::from(seed));
          if (!w.run()) {
            how = w.wrong;
            break;
          }
        }
        char line[300];
        if (how.empty()) std::snprintf(line, sizeof line, "%-22s  NOT CAUGHT in %llu storms", BUGS[b].name, (unsigned long long)limit), ++missed;
        else std::snprintf(line, sizeof line, "%-22s  caught in storm %5llu: %s", BUGS[b].name, (unsigned long long)seed, how.c_str());
        std::lock_guard hold(lock);
        lines[b] = line;
      }
    });
  for (auto& t : crew) t.join();
  for (auto& [b, line] : lines) std::puts(line.c_str());
  std::printf("%zu of %zu caught\n", lines.size() - std::size_t(missed), lines.size());
  return missed ? 1 : 0;
#else
  (void)a;
  return std::puts("Planting bugs needs bin/storm-bugs."), 2;
#endif
}

}  // namespace

int main(int argc, char** argv) {
  std::string what = argc > 1 ? argv[1] : "";
  Args a(argc, argv);
  if (a.named.count("bug")) {
#ifdef BREAKFIX_BUGS
    for (int i = 0; i < int(Bug::COUNT); ++i)
      if (a.named["bug"] == BUGS[i].name) planted = Bug(i);
    if (planted == Bug::none) return std::fprintf(stderr, "There's no bug called %s. storm-bugs bugs lists them.\n", a.named["bug"].c_str()), 2;
#else
    return std::fprintf(stderr, "Planting bugs needs bin/storm-bugs.\n"), 2;
#endif
  }
  Plan plan;
  u64 seed = 0;
  bool given = a.plain.size() == 1 && Plan::read(a.plain[0], plan);
  if (a.plain.size() == 1 && read_uint(a.plain[0], seed)) plan = Plan::from(seed), given = true;
  if (what == "run" && a.plain.empty()) return run(a);
  if (what == "bugs" && a.plain.empty()) return bugs(a);
  if (what == "shrink" && given) return shrink(plan);
  if (what == "replay" && given) {
    print_plan(plan);
    std::puts("");
    tell(plan, a.named.count("client") ? int(a.num("client", 0)) : -1, a.num("last", 60));
    return 0;
  }
  std::fputs(USAGE, stderr);
  return 2;
}
