// The parts on their own: messages, the journal, the order book. And every bug the simulator found in this code.
#include "../src/exchange.hpp"
#include "../src/shrink.hpp"
#include "../src/story.hpp"
#include "../src/trader.hpp"
#include "check.hpp"

using namespace bf;

namespace {

constexpr i64 NOON = 1'799'082'000 * SEC;  // 4 January 2027, 17:00 UTC

std::string soh(std::string s) {
  for (char& c : s)
    if (c == '|') c = SOH;
  return s;
}
std::string beat(u32 n, const char* text = "x") {
  Writer w;
  return std::string(w.start("0", n, "T1", "BFX", NOON).put(tag::Text, text).finish());
}
Msg read_msg(const std::string& s) {
  Msg m;
  CHECK(next_frame(s).what == Frame::ok && next_frame(s).size == s.size());
  CHECK(parse(s, m));
  return m;
}

}  // namespace

// ---------- messages ----------

TEST("a message says what was put in it") {
  Writer w;
  std::string s(w.start("D", 12, "T1", "BFX", NOON + 5 * MS).put(tag::ClOrdID, "T1-3").put(tag::Side, '1').price(tag::Price, 200'225).put(tag::OrderQty, 100).finish());
  CHECK(s == soh("8=FIX.4.4|9=80|35=D|34=12|49=T1|56=BFX|52=20270104-17:00:00.005|11=T1-3|54=1|44=20.0225|38=100|10=") + s.substr(s.size() - 4));
  Msg m = read_msg(s);
  CHECK(m.type == "D" && m.seq == 12 && m[tag::ClOrdID] == "T1-3" && m.price(tag::Price) == 200'225 && m.num(tag::OrderQty) == 100 && m.bad < 0);
  CHECK(!m.has(tag::Symbol) && m[9999].empty());
}
TEST("the checksum matches a message from somewhere else") {  // the example in the FIX documentation's style, worked out by hand
  std::string s = soh("8=FIX.4.4|9=5|35=0|");
  int sum = 0;
  for (char c : s) sum += c;
  CHECK(checksum(s) == sum % 256);
}
TEST("prices keep two decimals, or more when they need them") {
  for (auto [px, text] : {std::pair<i64, const char*>{200'000, "20.00"}, {200'100, "20.01"}, {200'150, "20.015"}, {200'001, "20.0001"}, {1, "0.0001"}, {0, "0.00"}}) {
    Writer w;
    w.start("8", 1, "a", "b", 0).price(tag::Price, px);
    std::string s(w.fields());
    CHECK(s.substr(s.find("44=") + 3, s.size() - s.find("44=") - 4) == text);
    i64 back = -1;
    CHECK(read_price(text, back) && back == px);
  }
  i64 v;
  for (const char* bad : {"", "-1", "1.23456", "1,5", " 1", "abc", "1e5", ".5", "1234567890123"}) CHECK(!read_price(bad, v));
}
TEST("times survive a round trip, also around leap days and midnight") {
  for (i64 s : {i64(0), i64(951'782'399), i64(951'782'400), i64(1'709'164'800), i64(1'799'082'000), i64(4'102'444'799)}) {
    char b[STAMP];
    put_time(b, s * SEC + 987 * MS);
    i64 back = 0;
    CHECK(read_time({b, STAMP}, back) && back == s * SEC + 987 * MS);
  }
  char b[STAMP];
  put_time(b, 1'709'164'800 * SEC);
  CHECK(string_view(b, STAMP) == "20240229-00:00:00.000");
  i64 v;
  for (const char* bad : {"", "20240229", "99991231-23:59:59", "20241329-00:00:00", "20240229-24:00:00", "20240229 00:00:00", "2024022x-00:00:00", "20240229-00:00:00.12"}) CHECK(!read_time(bad, v));
}
TEST("a message can arrive in any pieces, and several can arrive at once") {
  std::string all = beat(1) + beat(2, "8=FI") + beat(3);
  for (std::size_t a = 0; a <= all.size(); ++a)
    for (std::size_t b = a; b <= all.size(); b += 7) {
      Stream in;
      u32 next = 1;
      auto on = [&](const Msg& m) {
        CHECK(m.seq == next);
        return ++next, true;
      };
      in.feed(string_view(all).substr(0, a), on);
      in.feed(string_view(all).substr(a, b - a), on);
      in.feed(string_view(all).substr(b), on);
      CHECK(next == 4 && in.garbled == 0 && in.rest.empty());
    }
}
TEST("whatever single bit is flipped, the message is never taken for a good one") {
  std::string good = beat(1), after = beat(2);
  for (std::size_t i = 0; i < good.size() * 8; ++i) {
    std::string bad = good;
    bad[i / 8] ^= char(1 << (i % 8));
    Stream in;
    std::vector<u32> seen;
    auto on = [&](const Msg& m) { return seen.push_back(m.seq), true; };
    in.feed(bad + after, on);
    in.feed(beat(3) + std::string(1100, 'x'), on);  // a broken length can swallow what follows, but only for a while
    CHECK(std::find(seen.begin(), seen.end(), 1) == seen.end() && in.garbled > 0);
    CHECK(!seen.empty() && seen.back() == 3);
  }
}
TEST("rubbish is thrown away, and doesn't pile up") {
  Rng r{7};
  Stream in;
  for (int i = 0; i < 3000; ++i) {
    std::string junk;
    for (i64 n = r.between(1, 300); n--;) junk += char(r.below(256));
    if (r.one_in(5)) junk += "8=FIX.4.4\x01" "9=" + std::to_string(r.below(3000)) + "\x01";
    in.feed(junk, [&](const Msg&) { return true; });
    CHECK(in.rest.size() <= MAX_MSG + 8);
  }
}
TEST("a message that doesn't fit is noticed, not cut short") {
  Writer w;
  w.start("0", 1, "a", "b", 0);
  for (int i = 0; i < 100; ++i) w.put(tag::Text, "twenty characters...");
  CHECK(!w.ok());
}

// ---------- the journal ----------

TEST("the journal gives back what was written") {
  std::string file;
  journal::add(file, {Event::start, -1, {1, 2}, {}}, 0);
  journal::add(file, {Event::bytes, 7, {3, 4}, "hello"}, 0);
  int n = 0;
  auto end = journal::replay(file, [&](const Event& e) {
    if (n++) CHECK(e.kind == Event::bytes && e.conn == 7 && e.t.mono == 3 && e.t.wall == 4 && e.data == "hello");
  });
  CHECK(n == 2 && end.at == file.size() && !end.damaged);
}
TEST("cut off anywhere, the journal gives back the whole records before the cut") {
  std::string file;
  std::vector<std::size_t> ends{0};
  for (int i = 0; i < 5; ++i) journal::add(file, {Event::bytes, i, {i, i}, std::string(std::size_t(i * 9), 'a')}, 0), ends.push_back(file.size());
  for (std::size_t cut = 0; cut <= file.size(); ++cut) {
    std::size_t n = 0;
    auto end = journal::replay(string_view(file).substr(0, cut), [&](const Event&) { ++n; });
    CHECK(end.at == ends[n] && ends[n] <= cut && (n == 5 || ends[n + 1] > cut) && !end.damaged);
  }
}
TEST("one flipped bit: damage if it was already safe, just an unfinished write if it wasn't") {
  std::string file;
  std::vector<std::size_t> starts;
  std::size_t safe = 0;
  for (int i = 0; i < 6; ++i) {  // three saves of two records each
    starts.push_back(file.size());
    journal::add(file, {Event::bytes, i, {i, i}, "some data"}, safe);
    if (i % 2) safe = file.size();
  }
  for (std::size_t bit = 0; bit < file.size() * 8; ++bit) {
    std::string bad = file;
    bad[bit / 8] ^= char(1 << (bit % 8));
    std::size_t n = 0;
    auto end = journal::replay(bad, [&](const Event&) { ++n; });
    CHECK(n == bit / 8 / (file.size() / 6));       // stops exactly at the bad record
    CHECK(end.damaged == (bit / 8 < starts[4]));   // the last save can't be told apart from an unfinished one
  }
}

// ---------- the order book ----------

TEST("best price first, and at one price first come first served") {
  std::vector<Order> all(1);
  auto book = std::make_unique<Book>();
  auto add = [&](u8 side, i64 cents, u32 qty) {
    Order o;
    o.id = u32(all.size()), o.side = side, o.px = cents * Book::TICK, o.qty = o.left = qty;
    all.push_back(o);
    std::vector<Trade> t;
    book->match(all, all.back(), [&](Order& m, u32 n, i64 px) { t.push_back({m.id, all.back().id, n, px}); });
    if (all.back().left) book->add(all, all.back());
    return t;
  };
  add(SELL, 2002, 10), add(SELL, 2001, 10), add(SELL, 2001, 20), add(SELL, 4095, 5);
  CHECK(book->best(SELL) == 2001 && book->best(BUY) == -1);
  auto t = add(BUY, 2002, 35);
  CHECK(t == std::vector<Trade>{{2, 5, 10, 200'100}, {3, 5, 20, 200'100}, {1, 5, 5, 200'200}});
  CHECK(book->best(SELL) == 2002 && all[1].left == 5 && all[1].cum == 5 && all[5].status == '2');
  book->remove(all, all[1]);
  CHECK(book->best(SELL) == 4095);
  book->remove(all, all[4]);
  CHECK(book->best(SELL) == -1);
}
TEST("the fast book and the slow one make the same trades, 200,000 orders long") {
  Exchange ex("BFX", {{"T1", "x"}});
  Tape tape;
  ex.tape = &tape;
  Rng r{11};
  Outbox out;
  Time t{0, NOON};
  auto feed = [&](string_view s) { ex.apply({Event::bytes, 1, t, s}, out), out.clear(); };
  ex.apply({Event::connect, 1, t, {}}, out);
  Writer w;
  feed(w.start("A", 1, "T1", "BFX", NOON).put(tag::EncryptMethod, '0').put(tag::HeartBtInt, 30).put(tag::Password, "x").finish());
  u32 seq = 2;
  for (int round = 0; round < 40; ++round) {
    for (int i = 0; i < 5000; ++i) {
      bool cancel = i > 10 && r.one_in(3);
      w.start(cancel ? "F" : "D", seq++, "T1", "BFX", NOON).put(tag::ClOrdID, std::to_string(round * 5000 + i)).put(tag::Symbol, SHARES[r.below(3)]);
      w.put(tag::Side, r.one_in(2) ? '1' : '2').time(tag::TransactTime, NOON);
      if (cancel) w.put(tag::OrigClOrdID, std::to_string(round * 5000 + i - r.between(1, 9))).put(tag::OrderQty, 1);
      else {
        w.put(tag::OrderQty, r.between(1, 500)).put(tag::OrdType, r.one_in(9) ? '1' : '2').price(tag::Price, (1000 + r.between(-150, 150)) * Book::TICK);
        if (r.one_in(9)) w.put(tag::TimeInForce, '3');
      }
      feed(w.finish());
    }
    // Start each round with an empty book, or the slow engine would take all day.
    for (u32 id = 1; id < ex.orders.size(); ++id)
      if (ex.orders[id].left) feed(w.start("F", seq++, "T1", "BFX", NOON).put(tag::ClOrdID, "c" + std::to_string(id)).put(tag::OrigClOrdID, ex.orders[id].clid()).put(tag::Symbol, "NOVA").put(tag::Side, '1').time(tag::TransactTime, NOON).put(tag::OrderQty, ex.orders[id].qty).finish());
  }
  CHECK(ex.orders.size() > 100'000 && tape.trades.size() > 50'000 && ex.sessions[0].next_in == seq);
  CHECK(match_slowly(ex.orders, tape.ops) == tape.trades);
}

// ---------- what the exchange answers ----------

struct Desk {  // one member of the exchange, logged on
  Exchange ex{"BFX", {{"T1", "x"}}};
  Outbox out;
  u32 seq = 1;
  Desk() {
    ex.apply({Event::connect, 1, {0, NOON}, {}}, out);
    say("A", "98=0|108=30|554=x|");
  }
  std::string say(const char* type, const std::string& fields) {  // returns everything the exchange says back
    out.clear();
    Writer w;
    ex.apply({Event::bytes, 1, {0, NOON}, w.start(type, seq++, "T1", "BFX", NOON).body(soh(fields)).finish()}, out);
    std::string all = "|" + out.bytes;
    std::replace(all.begin(), all.end(), SOH, '|');
    return all;
  }
};
bool all_in(const std::string& text, std::initializer_list<const char*> parts) {
  return std::all_of(parts.begin(), parts.end(), [&](const char* p) { return text.find(p) != std::string::npos; });
}
const std::string LONG(200, 'x'), ORDER = "54=1|60=20270104-17:00:00|38=10|40=2|44=20.00|", CANCEL = "54=1|60=20270104-17:00:00|38=10|";

TEST("an unknown share comes back under the name the client used") {
  CHECK(all_in(Desk().say("D", "11=1|55=GOLD|" + ORDER), {"|35=8|", "|39=8|", "|55=GOLD|", "|103=1|"}));
}
TEST("cancelling an unknown order: OrderID is NONE") {
  CHECK(all_in(Desk().say("F", "41=nope|11=c1|55=NOVA|" + CANCEL), {"|35=9|", "|37=NONE|", "|39=8|", "|41=nope|", "|102=1|", "|434=1|"}));
}
TEST("an order sent twice is refused, and doesn't trade twice") {
  Desk d;
  d.say("D", "11=1|55=NOVA|" + ORDER);
  CHECK(all_in(d.say("D", "11=1|55=NOVA|" + ORDER), {"|35=8|", "|39=8|", "|103=6|"}));
  CHECK(d.say("D", "97=Y|11=1|55=NOVA|" + ORDER) == "|");  // (19) PossResend: they weren't sure we had it, and we do
  CHECK(d.ex.orders.size() == 2);
}
TEST("a cancel needs a quantity in FIX 4.4") {
  CHECK(all_in(Desk().say("F", "41=1|11=c1|55=NOVA|54=1|60=20270104-17:00:00|"), {"|35=3|", "|371=38|", "|373=1|"}));
}
TEST("values that are too long are refused, never cut short") {
  CHECK(all_in(Desk().say("D", "11=" + LONG + "|55=NOVA|" + ORDER), {"|35=3|", "|371=11|", "|373=5|"}));
  CHECK(all_in(Desk().say("D", "11=1|55=" + LONG + "|" + ORDER), {"|35=3|", "|371=55|", "|373=5|"}));
  CHECK(all_in(Desk().say("F", "41=" + LONG + "|11=c1|55=NOVA|" + CANCEL), {"|35=3|", "|371=41|", "|373=5|"}));
  CHECK(all_in(Desk().say("F", "41=1|11=" + LONG + "|55=NOVA|" + CANCEL), {"|35=3|", "|371=11|", "|373=5|"}));
  CHECK(all_in(Desk().say("1", "112=" + LONG + "|"), {"|35=3|", "|371=112|", "|373=5|"}));
  CHECK(all_in(Desk().say(LONG.c_str(), "58=hello|"), {"|35=3|", "|372=xxxxxxxx|", "|373=11|"}));
}

// ---------- the simulator ----------

TEST("the same seed always gives the same storm") {
  for (u64 seed : {3, 14, 159}) {
    World a(Plan::from(seed)), b(Plan::from(seed));
    CHECK(a.run() && b.run() && a.digest() == b.digest() && a.now == b.now && a.stats.messages == b.stats.messages);
  }
}
TEST("storms that once broke something, in the exchange or in the simulator itself") {
  for (u64 seed : {24, 25, 67, 167, 364, 433, 483, 12'912, 325'731, 359'641, 3'955'925}) {
    World w(Plan::from(seed));
    CHECK(w.run());
  }
}
TEST("a plan can be written down and read back") {
  for (u64 seed = 1; seed < 300; ++seed) {
    Plan p = Plan::from(seed), q;
    CHECK(Plan::read(p.text(), q) && q.text() == p.text());
  }
  Plan q;
  for (const char* bad : {"", "1", "1.2.3", "x.2.10000000000.1.1000000.0.1000", "1.99.10000000000.1.1000000.0.1000", "1.2.10000000000.1.1000000.0.1000~nonsense.1.1.1.1"}) CHECK(!Plan::read(bad, q));
}

// ---------- bugs that the simulator found in this code while it was being written ----------

TEST("found by storm 25: a resent message never claims it was first sent in the future") {
  Session s;
  s.me = "BFX", s.peer = "T1";
  Outbox out;
  s.state = Session::up, s.conn = 1;
  s.send('8', soh("37=1|"), {0, NOON}, out);
  out.clear();
  Msg ask;
  Writer w;
  Time later{SEC, NOON - 3600 * SEC};  // the clock was an hour fast, and has been put right
  std::string request(w.start("2", 1, "T1", "BFX", later.wall).put(tag::BeginSeqNo, 1).put(tag::EndSeqNo, 0).finish());
  parse(request, ask);
  s.receive(ask, later, out, [](const Msg&) { return Verdict{}; });
  CHECK(out.items.size() == 1);
  Msg m;
  parse(out.data(out.items[0]), m);
  CHECK(m.yes(tag::PossDupFlag) && m[tag::OrigSendingTime] == m[tag::SendingTime]);
}
TEST("found by storm 433: a message that isn't next is never refused, because it will be sent again") {
  Session s;
  s.me = "BFX", s.peer = "T1";
  Outbox out;
  s.state = Session::up, s.conn = 1;
  Writer w;
  Msg m;
  std::string early(w.start("D", 5, "T1", "BFX", NOON - 3600 * SEC).put(tag::ClOrdID, "a").finish());
  parse(early, m);
  s.receive(m, {0, NOON}, out, [](const Msg&) { return Verdict{}; });
  for (auto& i : out.items)
    if (!i.close) CHECK(parse(out.data(i), m) && m.type == "5");  // goodbye because of the clock, but no Reject
  CHECK(s.next_in == 1);
}

TEST("found by storm 3,955,925: a complaint about numbers only counts on the connection in use") {
  Writer w;
  std::string text(w.start("5", 8, "BFX", "T1", NOON).put(tag::Text, "MsgSeqNum too low, expecting 11 but received 7").finish());
  Msg bye = read_msg(text);  // a Msg points into the text it was read from
  CHECK(Police().hear(bye, true) != nullptr);   // on the client's own connection, somebody has lost count
  CHECK(Police().hear(bye, false) == nullptr);  // on one it left long ago, an old message arrived late
}

int main() { return run_tests(); }
