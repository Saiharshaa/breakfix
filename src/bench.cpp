// How long does it take? Three questions:
//   1. How long does the exchange think about one order, from the bytes that came in to the bytes that go out?
//   2. How fast does it come back from a crash?
//   3. How long does a client wait over a real socket, with and without waiting for the disk?
#include <algorithm>
#include <atomic>
#include <memory>
#include <new>
#include <thread>

#include "host.hpp"
#include "sim.hpp"

using namespace bf;

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"  // it doesn't see that new and delete are both ours
#endif
static std::atomic<u64> allocations{0};
void* operator new(std::size_t n) {
  allocations.fetch_add(1, std::memory_order_relaxed);
  if (void* p = std::malloc(n)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

const std::vector<Member> MEMBERS = {{"T1", "a"}, {"T2", "b"}};

i64 ns() {
#ifdef __APPLE__
  return i64(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));  // the usual clock only counts whole microseconds on a Mac
#endif
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return i64(t.tv_sec) * SEC + t.tv_nsec;
}

void print(const char* what, std::vector<i64>& t) {
  std::sort(t.begin(), t.end());
  auto at = [&](double q) { return double(t[std::size_t(q * double(t.size() - 1))]); };
  bool us = at(0.5) > 10'000;
  double k = us ? 1000 : 1;
  std::printf("  %-34s median %7.1f  99%% %8.1f  99.9%% %8.1f %s\n", what, at(0.5) / k, at(0.99) / k, at(0.999) / k, us ? "us" : "ns");
}

struct Traffic {  // two clients that quote around the same price: two thirds orders, one third cancels
  std::vector<std::string> messages;
  std::vector<int> from;
  Traffic(std::size_t n, i64 wall) {
    Rng r{5};
    Writer w;
    u32 seq[2] = {2, 2};
    std::vector<std::string> ids[2];
    for (std::size_t i = 0; i < n; ++i) {
      int who = int(r.below(2));
      bool cancel = ids[who].size() > 20 && r.one_in(3);
      std::string id = std::to_string(i);
      w.start(cancel ? "F" : "D", seq[who]++, MEMBERS[std::size_t(who)].name, "BFX", wall).put(tag::ClOrdID, id).put(tag::Symbol, SHARES[r.below(SHARE_COUNT)]);
      w.put(tag::Side, r.one_in(2) ? '1' : '2').time(tag::TransactTime, wall);
      if (cancel) w.put(tag::OrigClOrdID, ids[who][ids[who].size() - std::size_t(r.between(1, 20))]).put(tag::OrderQty, 10);
      else w.put(tag::OrderQty, r.between(1, 20) * 10).put(tag::OrdType, '2').price(tag::Price, (2000 + r.between(-10, 10)) * Book::TICK), ids[who].push_back(id);
      messages.emplace_back(w.finish());
      from.push_back(who);
    }
  }
};

std::string hello(int who, i64 wall) {
  Writer w;
  return std::string(w.start("A", 1, MEMBERS[std::size_t(who)].name, "BFX", wall).put(tag::EncryptMethod, '0').put(tag::HeartBtInt, 300).put(tag::Password, MEMBERS[std::size_t(who)].password).finish());
}

void think(std::size_t n) {
  const i64 wall = World::OPENING;
  Traffic traffic(n, wall);
  auto ex = std::make_unique<Exchange>("BFX", MEMBERS);
  ex->reserve(n);
  Outbox out;
  std::string file;
  prepare(file, n * 300);
  auto feed = [&](Event::Kind k, int conn, string_view data) {
    Event e{k, conn, {0, wall}, data};
    journal::add(file, e, 0);
    ex->apply(e, out);
  };
  for (int who : {0, 1}) feed(Event::connect, who, {}), feed(Event::bytes, who, hello(who, wall));
  out.bytes.reserve(1 << 20), out.items.reserve(4096);
  std::vector<i64> times;
  prepare(times, n);
  u64 before = allocations;
  i64 start = ns();
  for (std::size_t i = 0; i < n; ++i) {
    out.clear();
    i64 t = ns();
    feed(Event::bytes, traffic.from[i], traffic.messages[i]);
    times.push_back(ns() - t);
  }
  i64 total = ns() - start;
  u64 used = allocations - before;
  std::printf("1. Thinking: %zu orders and cancels, %llu trades\n", n, (unsigned long long)ex->trades);
  print("one message, with its answers", times);
  std::printf("  %.0f ns on average, %.2f million a second on one core, %llu memory allocations\n\n", double(total) / double(n), double(n) * 1e3 / double(total), (unsigned long long)used);

  auto again = std::make_unique<Exchange>("BFX", MEMBERS);
  start = ns();
  u64 events = 0;
  journal::replay(file, [&](const Event& e) { again->apply(e, out), out.clear(), ++events; });
  total = ns() - start;
  std::printf("2. Coming back: %llu events (%.0f MB) read again in %.0f ms, %.2f million a second. Same state: %s\n\n", (unsigned long long)events, double(file.size()) / 1e6, double(total) / 1e6, double(events) * 1e3 / double(total), again->digest() == ex->digest() ? "yes" : "NO");
}

sockaddr_in here(int port) {
  sockaddr_in a{};
  a.sin_family = AF_INET, a.sin_port = htons(std::uint16_t(port)), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  return a;
}

int dial(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
  sockaddr_in a = here(port);
  if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) die("connect");
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
  return fd;
}

// The same trip to a program that sends everything straight back. Whatever this takes isn't the exchange's doing.
void echo(int rounds, int port) {
  int door = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
  sockaddr_in a = here(port);
  setsockopt(door, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
  if (bind(door, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(door, 1) != 0) die("listen");
  std::thread server([&] {
    int fd = accept(door, nullptr, nullptr);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
    char buf[4096];
    for (ssize_t n; (n = recv(fd, buf, sizeof buf, 0)) > 0;)
      if (send(fd, buf, std::size_t(n), 0) != n) break;
    close(fd);
  });
  int fd = dial(port);
  std::vector<i64> times;
  std::string m(170, 'x');  // about the size of an order
  for (int i = 0; i < rounds; ++i) {
    char buf[4096];
    i64 t = ns();
    if (send(fd, m.data(), m.size(), 0) != ssize_t(m.size())) die("send");
    for (std::size_t got = 0; got < m.size();) {
      ssize_t n = recv(fd, buf, sizeof buf, 0);
      if (n <= 0) die("recv");
      got += std::size_t(n);
    }
    times.push_back(ns() - t);
  }
  print("only an echo, no exchange", times);
  close(fd);
  server.join();
  close(door);
}

// A client that sends one order, waits for the answer, and only then sends the next.
void wait_for_answers(const std::string& path, bool careful, int rounds, int port) {
  unlink(path.c_str());
  std::atomic<bool> stop{false}, open{false};
  std::thread server([&] {
    Exchange ex("BFX", MEMBERS);
    Host<Exchange> host(ex, path, careful);
    host.listen("127.0.0.1", port);
    open = true;
    while (!stop) host.turn(20 * MS);
  });
  while (!open) std::this_thread::yield();
  int fd = dial(port);
  Stream in;
  auto ask = [&](string_view m) {
    if (send(fd, m.data(), m.size(), 0) != ssize_t(m.size())) die("send");
    for (bool done = false; !done;) {
      char buf[4096];
      ssize_t n = recv(fd, buf, sizeof buf, 0);
      if (n <= 0) die("recv");
      in.feed({buf, std::size_t(n)}, [&](const Msg&) { return done = true; });
    }
  };
  ask(hello(0, read_clocks().wall));
  std::vector<i64> times;
  Writer w;
  for (int i = 0; i < rounds; ++i) {
    i64 wall = read_clocks().wall;
    w.start("D", u32(i + 2), "T1", "BFX", wall).put(tag::ClOrdID, i).put(tag::Symbol, "NOVA").put(tag::Side, '1').time(tag::TransactTime, wall).put(tag::OrderQty, 100).put(tag::OrdType, '2').price(tag::Price, (1000 + i % 500) * Book::TICK);
    i64 t = ns();
    ask(w.finish());
    times.push_back(ns() - t);
  }
  print(careful ? "saved to disk before answering" : "answered without waiting", times);
  stop = true;
  close(fd);
  server.join();
  unlink(path.c_str());
}

}  // namespace

int main(int argc, char** argv) {
  std::string folder = argc > 1 ? argv[1] : ".";
  think(500'000);
  std::printf("3. Waiting: one order at a time over a real socket\n");
  echo(10'000, 19'880);
  wait_for_answers(folder + "/bench.log", false, 10'000, 19'881);
  wait_for_answers(folder + "/bench.log", true, 500, 19'882);
}
