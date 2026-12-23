// Clients from hell. They have the right password, and then they say anything at all: broken messages, impossible
// numbers, wrong orders, half a message and then silence. The exchange must not crash, and its books must stay right.
#include <chrono>
#include <cstdlib>

#include "../src/rules.hpp"
#include "../src/sim.hpp"

using namespace bf;

namespace {

const std::vector<Member> MEMBERS = {{"T1", "a"}, {"T2", "b"}, {"T3", "c"}};

std::string field(Rng& r) {
  switch (r.below(9)) {
    case 0: return "";
    case 1: return std::to_string(r.below(100));
    case 2: return std::to_string(r.next());
    case 3: return "-1";
    case 4: return "Y";
    case 5: {
      std::string whole = std::to_string(r.below(50));
      return whole + "." + std::to_string(r.below(100'000));
    }
    case 6: return std::string(std::size_t(r.below(300)), 'x');
    case 7: return "20270104-17:00:00";
    default: return std::string(1, char(r.below(256)));
  }
}

std::string message(Rng& r, int who, u32 seq, i64 wall) {
  static const std::string odd(200, 'Q');
  const char* types[] = {"D", "D", "D", "D", "F", "F", "0", "1", "2", "2", "3", "4", "4", "5", "A", "8", "j", "E", "ZZ", "AE"};
  constexpr int tags[] = {7, 11, 16, 34, 36, 38, 40, 41, 43, 44, 45, 52, 54, 55, 59, 60, 97, 98, 108, 112, 122, 123, 141, 554, 999};
  Writer w;
  const char* type = r.one_in(200) ? odd.c_str() : types[r.below(20)];
  if (r.one_in(20)) seq += u32(r.between(-3, 5));
  w.start(type, seq, MEMBERS[std::size_t(who)].name, "BFX", r.one_in(30) ? wall + r.between(-300, 300) * SEC : wall);
  if (r.one_in(12)) w.put(tag::PossDupFlag, 'Y').time(tag::OrigSendingTime, wall - r.between(-5, 50) * SEC);
  auto say = [&](int t, auto normal) {  // now and then something else than what belongs there
    if (r.one_in(40)) w.put(t, field(r));
    else w.put(t, normal);
  };
  if (*type == 'D' || *type == 'F') {
    say(tag::ClOrdID, r.below(200));
    say(tag::Symbol, SHARES[r.below(SHARE_COUNT)]);
    say(tag::Side, r.one_in(2) ? '1' : '2');
    if (r.one_in(40)) w.put(tag::TransactTime, field(r));
    else w.time(tag::TransactTime, wall);
    say(tag::OrderQty, r.between(1, 50));
    if (*type == 'F') say(tag::OrigClOrdID, r.below(200));
    else {
      say(tag::OrdType, r.one_in(6) ? '1' : '2');
      if (r.one_in(40)) w.put(tag::Price, field(r));
      else w.price(tag::Price, r.between(1990, 2010) * Book::TICK);
    }
  }
  if (*type == 'A') w.put(tag::EncryptMethod, '0').put(tag::HeartBtInt, 30).put(tag::Password, MEMBERS[std::size_t(who)].password);
  if (*type == '1') w.put(tag::TestReqID, field(r));
  if (*type == '2') w.put(tag::BeginSeqNo, r.below(40)).put(tag::EndSeqNo, r.one_in(2) ? 0 : r.below(40));
  if (*type == '4') w.put(tag::GapFillFlag, r.one_in(3) ? 'N' : 'Y').put(tag::NewSeqNo, seq + r.between(0, 6));
  for (i64 n = r.one_in(4) ? r.below(4) : 0; n--;) w.put(tags[r.below(25)], field(r));
  std::string s(w.finish());
  if (r.one_in(15)) s[std::size_t(r.below(i64(s.size())))] = char(r.below(256));
  if (r.one_in(40)) s.resize(std::size_t(r.below(i64(s.size()))));
  return s;
}

const char* wrong(const Exchange& ex) {  // walks through everything, and trusts nothing
  std::vector<u64> waiting(SHARE_COUNT * 2);
  i64 shares[2] = {0, 0}, money[2] = {0, 0};
  for (std::size_t i = 1; i < ex.orders.size(); ++i) {
    const Order& o = ex.orders[i];
    if (o.cum + o.left > o.qty) return "more was traded than ordered";
    if ((o.status == '0' || o.status == '1') != (o.left > 0)) return "an order's status doesn't fit what's left of it";
    shares[o.side] += o.cum, money[o.side] += o.paid;
  }
  if (shares[0] != shares[1] || money[0] != money[1]) return "what was bought isn't what was sold";
  for (int s = 0; s < SHARE_COUNT; ++s)
    if (int bid = ex.book(s).best(BUY), ask = ex.book(s).best(SELL); bid >= 0 && ask >= 0 && bid >= ask) return "the best buyer and seller should have traded";
  return nullptr;
}

bool attack(u64 seed, u64& messages, u64& orders, u64& trades) {
  Rng r{seed};
  Exchange ex("BFX", MEMBERS);
  Outbox out;
  std::string file;
  Time t{0, World::OPENING};
  int conns = 0;
  struct Line {
    int conn = 0;
    std::string rest;
  } lines[3];
  auto feed = [&](Event::Kind k, int conn, string_view data = {}) {
    Event e{k, conn, t, data};
    journal::add(file, e, 0);
    ex.apply(e, out);
    for (auto& i : out.items) {
      Msg m;
      if (!i.close && (next_frame(out.data(i)).what != Frame::ok || !parse(out.data(i), m) || m.bad >= 0 || missing(m))) {
        std::string s(out.data(i));
        std::replace(s.begin(), s.end(), SOH, '|');
        std::printf("seed %llu: the exchange sent a bad message: %s\n", (unsigned long long)seed, s.c_str());
        std::exit(1);
      }
      if (i.close)
        for (auto& l : lines)
          if (l.conn == i.conn) l = {};
    }
    out.clear();
  };
  feed(Event::start, -1);
  for (int step = 0; step < 400; ++step) {
    i64 pass = r.one_in(30) ? r.below(40 * SEC) : r.below(20 * MS);
    t.mono += pass, t.wall += pass;
    int who = int(r.below(3));
    Line& l = lines[who];
    if (!l.conn) {
      l.conn = ++conns;
      feed(Event::connect, l.conn);
      Writer w;
      l.rest = w.start("A", ex.sessions[std::size_t(who)].next_in + u32(r.one_in(5) ? r.below(4) : 0), MEMBERS[std::size_t(who)].name, "BFX", t.wall).put(tag::EncryptMethod, '0').put(tag::HeartBtInt, 30).put(tag::Password, MEMBERS[std::size_t(who)].password).finish();
    }
    for (i64 n = r.between(1, 4); n--; ++messages) l.rest += message(r, who, ex.sessions[std::size_t(who)].next_in + u32(n ? 1 : 0), t.wall);
    std::size_t take = r.one_in(3) ? std::size_t(r.below(i64(l.rest.size()) + 1)) : l.rest.size();
    std::string now = l.rest.substr(0, take);
    l.rest.erase(0, take);
    feed(Event::bytes, l.conn, now);
    if (l.conn && r.one_in(60)) feed(Event::disconnect, l.conn), l = {};
    if (ex.deadline() <= t.mono) feed(Event::tick, -1);
    if (r.one_in(200)) feed(Event::start, -1), lines[0] = lines[1] = lines[2] = {};
  }
  orders += ex.orders.size() - 1, trades += ex.trades;
  if (const char* w = wrong(ex)) return std::printf("seed %llu: %s\n", (unsigned long long)seed, w), false;
  Exchange again("BFX", MEMBERS);
  journal::replay(file, [&](const Event& e) { again.apply(e, out), out.clear(); });
  if (again.digest() != ex.digest()) return std::printf("seed %llu: the journal tells another story\n", (unsigned long long)seed), false;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  double seconds = argc > 1 ? std::atof(argv[1]) : 10;
  u64 seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1, messages = 0, orders = 0, trades = 0, first = seed;
  auto start = std::chrono::steady_clock::now();
  for (; std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < seconds; ++seed)
    if (!attack(seed, messages, orders, trades)) return 1;
  auto n = [](u64 v) { return (unsigned long long)v; };
  std::printf("%llu attacks: %llu messages, %llu orders, %llu trades, and the exchange is still standing\n", n(seed - first), n(messages), n(orders), n(trades));
}
