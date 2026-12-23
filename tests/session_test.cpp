// The official FIX session test cases, one by one. The number in front of each name is the case in that list.
#include "../src/session.hpp"

#include "../src/exchange.hpp"
#include "check.hpp"

using namespace bf;

namespace {

constexpr i64 NOON = 1'799'082'000 * SEC;

std::string pipes(string_view s) {  // easier to read in a test than the real separator
  std::string t(s);
  for (char& c : t)
    if (c == SOH) c = '|';
  return t;
}

// The other side of the line, played by hand: it can say anything, including things it shouldn't.
struct Peer {
  Exchange ex{"BFX", {{"T1", "pw"}, {"T2", "pw2"}}};
  Outbox out;
  Time now{0, NOON};
  int conn = 0, next_conn = 0;
  u32 seq = 1;                    // the number we'll use next
  std::vector<std::string> got;   // what the exchange answered, on any connection
  std::vector<int> closed;        // the connections it closed

  Peer() { event(Event::start, -1); }

  void event(Event::Kind k, int c, string_view data = {}) {
    ex.apply({k, c, now, data}, out);
    for (auto& i : out.items) i.close ? closed.push_back(i.conn) : got.push_back(pipes(out.data(i)));
    out.clear();
  }
  void connect() { event(Event::connect, conn = ++next_conn); }
  void raw(string_view bytes) { event(Event::bytes, conn, bytes); }
  void wait(i64 ns) {  // time passes, and the exchange looks at its timers whenever one is due
    i64 end = now.mono + ns;
    for (i64 d; (d = ex.deadline()) <= end;) {
      now.wall += std::max<i64>(0, d - now.mono), now.mono = std::max(now.mono, d);
      event(Event::tick, -1);
    }
    now.wall += end - now.mono, now.mono = end;
  }

  // A message with the right header, unless extra says otherwise. Fields look like "11=a|38=100".
  std::string make(string_view type, u32 n, std::string fields = "", i64 sent = 0) {
    Writer w;
    w.start(type, n, "T1", "BFX", sent ? sent : now.wall);
    for (char& c : fields)
      if (c == '|') c = SOH;
    if (!fields.empty()) fields += SOH;
    return std::string(w.body(fields).finish());
  }
  void say(string_view type, std::string fields = "") { raw(make(type, seq++, std::move(fields))); }
  void logon() {
    connect();
    say("A", "98=0|108=30|554=pw");
    got.clear();
  }
  void order(const std::string& id, const std::string& more = "38=100|40=2|44=20.00", const std::string& head = "") {
    say("D", head + "11=" + id + "|55=NOVA|54=1|60=20270104-17:00:00|" + more);
  }

  // Did it answer with a message that has all of these fields, like "35=2|7=5"?
  bool heard(string_view fields) const {
    for (auto& g : got) {
      bool all = true;
      for (string_view rest = fields; all && !rest.empty();) {
        auto cut = rest.find('|');
        all = ("|" + g).find("|" + std::string(rest.substr(0, cut)) + "|") != std::string::npos;
        rest.remove_prefix(cut == string_view::npos ? rest.size() : cut + 1);
      }
      if (all) return true;
    }
    return false;
  }
  Session& session() { return ex.sessions[0]; }
  bool hung_up() const { return !closed.empty() && closed.back() == conn; }
};

}  // namespace

// ---------- 1S: someone connects ----------

TEST("1S.a1  a good Logon gets a Logon back") {
  Peer p;
  p.connect();
  p.say("A", "98=0|108=30|554=pw");
  CHECK(p.heard("35=A|34=1|49=BFX|56=T1|108=30"));
  CHECK(p.session().state == Session::up && p.session().next_in == 2);
}
TEST("1S.a2  a Logon with a number that's too high gets a Logon, then a ResendRequest") {
  Peer p;
  p.connect();
  p.seq = 7;
  p.say("A", "98=0|108=30|554=pw");
  CHECK(p.got.size() == 2 && p.got[0].find("|35=A|") != std::string::npos && p.got[1].find("|35=2|") != std::string::npos);
  CHECK(p.heard("35=2|7=1|16=0") && p.session().next_in == 1);
}
TEST("1S.b   a second Logon for someone who is already here is hung up on, without a word") {
  Peer p;
  p.logon();
  int first = p.conn;
  p.connect();
  p.seq = 1;
  p.say("A", "98=0|108=30|554=pw");
  CHECK(p.hung_up() && p.session().conn == first && p.session().state == Session::up);
  CHECK(!p.heard("35=5") && !p.heard("35=A"));
}
TEST("1S.b   if the first line is really dead, the newcomer gets in seconds later") {
  Peer p;
  p.logon();
  p.connect();
  p.seq = 2;
  std::string hello = p.make("A", 2, "98=0|108=30|554=pw");
  p.raw(hello);
  CHECK(p.heard("35=1"));  // "are you still there?" on the old line
  p.wait(3 * SEC);         // no answer
  p.connect();
  p.say("A", "98=0|108=30|554=pw");
  CHECK(p.heard("35=A") && p.session().conn == p.conn && p.session().state == Session::up);
}
TEST("1S.c   a stranger is hung up on, without a word") {
  for (std::string who : {"554=wrong", "554=", ""}) {
    Peer p;
    p.connect();
    p.say("A", "98=0|108=30" + (who.empty() ? who : "|" + who));
    CHECK(p.hung_up() && p.got.empty() && p.session().next_in == 1);
  }
}
TEST("1S.d   a Logon with an impossible heartbeat is refused") {
  for (std::string beat : {"0", "301", "x"}) {
    Peer p;
    p.connect();
    p.say("A", "98=0|108=" + beat + "|554=pw");
    CHECK(p.hung_up() && p.heard("35=5"));
  }
}
TEST("1S.e   the first message has to be a Logon") {
  Peer p;
  p.connect();
  p.order("a");
  CHECK(p.hung_up() && p.got.empty());
}
TEST("1S     someone who connects and says nothing is hung up on after ten seconds") {
  Peer p;
  p.connect();
  p.wait(9 * SEC);
  CHECK(!p.hung_up());
  p.wait(2 * SEC);
  CHECK(p.hung_up());
}

// ---------- 2: receiving ----------

TEST("2a     the expected number is accepted") {
  Peer p;
  p.logon();
  p.order("a");
  CHECK(p.heard("35=8|150=0|11=a") && p.session().next_in == 3);
}
TEST("2b     a number that's too high: ask for the gap, and don't touch the message") {
  Peer p;
  p.logon();
  p.seq = 5;
  p.order("later");
  CHECK(p.heard("35=2|7=2|16=0") && !p.heard("35=8") && p.session().next_in == 2);
  p.got.clear();
  p.seq = 6;
  p.order("later2");
  CHECK(p.got.empty());  // it has already asked, and asking for every message would start a storm
}
TEST("2b     the gap is filled, and everything is handled once and in order") {
  Peer p;
  p.logon();
  std::string sent = "20270104-16:59:00.000";
  p.raw(p.make("D", 3, "11=b|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00"));
  p.raw(p.make("D", 2, "43=Y|122=" + sent + "|11=a|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00"));
  p.raw(p.make("D", 3, "43=Y|122=" + sent + "|11=b|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00"));
  CHECK(p.session().next_in == 4 && p.ex.orders.size() == 3);
  CHECK(p.ex.orders[1].clid() == "a" && p.ex.orders[2].clid() == "b");
}
TEST("2c     a number that's too low, and not marked as a repeat: goodbye") {
  Peer p;
  p.logon();
  p.order("a");
  p.seq = 2;
  p.order("b");
  CHECK(p.heard("35=5|58=MsgSeqNum too low, expecting 3 but received 2") && p.hung_up() && p.ex.orders.size() == 2);
}
TEST("2d     a garbled message is ignored, and the next one shows that something is missing") {
  Peer p;
  p.logon();
  std::string m = p.make("D", p.seq++, "11=a|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00");
  m[m.size() / 2] ^= 1;
  p.raw(m);
  CHECK(p.got.empty() && p.session().next_in == 2);
  p.say("0");
  CHECK(p.heard("35=2|7=2|16=0"));
}
TEST("2e     a repeat of something we've handled is ignored") {
  Peer p;
  p.logon();
  p.order("a");
  p.got.clear();
  p.seq = 2;
  p.order("a", "38=100|40=2|44=20.00", "43=Y|122=20270104-16:59:00|");
  CHECK(p.got.empty() && p.ex.orders.size() == 2 && p.session().next_in == 3);
}
TEST("2f     a repeat that says it was first sent later than now is refused") {
  Peer p;
  p.logon();
  p.order("a", "38=100|40=2|44=20.00", "43=Y|122=20270104-23:00:00|");
  CHECK(p.heard("35=3|45=2|373=10") && p.session().next_in == 3 && p.ex.orders.size() == 1 && !p.hung_up());
}
TEST("2g     a repeat that doesn't say when it was first sent is refused") {
  Peer p;
  p.logon();
  p.order("a", "38=100|40=2|44=20.00", "43=Y|");
  CHECK(p.heard("35=3|45=2|371=122|373=1") && p.session().next_in == 3 && p.ex.orders.size() == 1);
}
TEST("2i     the wrong FIX version: goodbye") {
  Peer p;
  p.logon();
  std::string m = p.make("0", p.seq);
  m.replace(m.find("FIX.4.4"), 7, "FIX.4.2");
  std::string body = m.substr(0, m.size() - 7);
  char sum[8];
  std::snprintf(sum, sizeof sum, "10=%03d", checksum(body));
  p.raw(body + sum + SOH);
  CHECK(p.heard("35=5|58=Incorrect BeginString") && p.hung_up());
}
TEST("2k     someone else's name in the message: refuse it and say goodbye") {
  Peer p;
  p.logon();
  Writer w;
  p.raw(w.start("0", p.seq, "T2", "BFX", p.now.wall).finish());
  CHECK(p.heard("35=3|373=9") && p.heard("35=5") && p.hung_up() && p.session().next_in == 3);
}
TEST("2m     the wrong length counts as garbled") {
  Peer p;
  p.logon();
  std::string m = p.make("0", p.seq, "58=hello");
  std::size_t at = m.find("9=") + 2;
  m[at + 1] = char(m[at + 1] == '9' ? '8' : m[at + 1] + 1);
  p.raw(m);
  p.raw(p.make("0", p.seq));
  CHECK(p.got.empty() && p.session().next_in == 3);  // skipped the bad one, and still found the good one behind it
}
TEST("2o     a clock that's more than two minutes off: refuse, and say goodbye") {
  for (i64 off : {121 * SEC, -121 * SEC}) {
    Peer p;
    p.logon();
    p.raw(p.make("0", p.seq, "", p.now.wall + off));
    CHECK(p.heard("35=3|371=52|373=10") && p.heard("35=5") && p.hung_up() && p.session().next_in == 3);
  }
  Peer p;
  p.logon();
  p.raw(p.make("0", p.seq, "", p.now.wall + 119 * SEC));
  CHECK(p.got.empty() && p.session().next_in == 3);
}
TEST("2q     a message type that doesn't exist is refused") {
  for (std::string t : {"ZZ", "!", "BZ", "0x"}) {
    Peer p;
    p.logon();
    p.say(t);
    CHECK(p.heard("35=3|45=2|372=" + t + "|373=11") && p.session().next_in == 3);
  }
}
TEST("2r     a message type that exists, but not here, gets a business reject") {
  for (std::string t : {"E", "AE", "V"}) {
    Peer p;
    p.logon();
    p.say(t);
    CHECK(p.heard("35=j|45=2|372=" + t + "|380=3") && p.session().next_in == 3);
  }
}
TEST("2t     the first three fields have to be 8, 9 and 35") {
  Peer p;
  p.logon();
  std::string m = "8=FIX.4.4|9=00000|34=2|35=0|49=T1|56=BFX|52=20270104-17:00:00|";
  for (char& c : m)
    if (c == '|') c = SOH;
  char len[8], sum[8];
  std::size_t body = m.find("34=");
  std::snprintf(len, sizeof len, "%05zu", m.size() - body);
  m.replace(m.find("00000"), 5, len);
  std::snprintf(sum, sizeof sum, "10=%03d", checksum(m));
  p.raw(m + sum + SOH);
  CHECK(p.got.empty() && p.session().next_in == 2);
}
TEST("3b     a wrong checksum counts as garbled") {
  Peer p;
  p.logon();
  std::string m = p.make("0", p.seq);
  m[m.size() - 2] = char(m[m.size() - 2] == '9' ? '0' : m[m.size() - 2] + 1);
  p.raw(m);
  CHECK(p.got.empty() && p.session().next_in == 2);
}

// ---------- 4 to 7: keeping in touch ----------

TEST("4a     after a quiet interval, send a Heartbeat") {
  Peer p;
  p.logon();
  p.wait(29 * SEC);
  CHECK(p.got.empty());
  p.wait(2 * SEC);
  CHECK(p.heard("35=0"));
}
TEST("4b     a TestRequest is answered with its own ID") {
  Peer p;
  p.logon();
  p.say("1", "112=hello?");
  CHECK(p.heard("35=0|112=hello?"));
}
TEST("5      a Heartbeat needs no answer") {
  Peer p;
  p.logon();
  p.say("0");
  CHECK(p.got.empty() && p.session().next_in == 3);
}
TEST("6      if they go quiet, ask. If they stay quiet, hang up") {
  Peer p;
  p.logon();
  p.wait(37 * SEC);
  CHECK(p.heard("35=1") && !p.hung_up());
  p.wait(36 * SEC);
  CHECK(p.hung_up() && p.session().state == Session::down);
}
TEST("6      anything they say counts as an answer") {
  Peer p;
  p.logon();
  for (int i = 0; i < 10; ++i) p.wait(37 * SEC), p.say("0");
  CHECK(!p.hung_up() && p.session().state == Session::up);
}
TEST("7      a Reject from them is accepted, and not argued with") {
  Peer p;
  p.logon();
  p.say("3", "45=1|58=no");
  CHECK(p.got.empty() && p.session().next_in == 3);
}

// ---------- 8 to 11: filling gaps ----------

TEST("8      resend orders and reports as they were, and skip the small talk") {
  Peer p;
  p.logon();                  // the exchange has used 1 for its Logon
  p.order("a");               // 2: got your order
  p.say("1", "112=x");        // 3: a heartbeat
  p.say("1", "112=y");        // 4: another one
  p.order("b");               // 5: got your order
  std::string before = p.got[0];
  p.got.clear();
  p.wait(5 * SEC);
  p.say("2", "7=1|16=0");
  CHECK(p.got.size() == 4);
  CHECK(p.heard("35=4|34=1|123=Y|36=2|43=Y"));
  CHECK(p.heard("35=8|34=2|43=Y|11=a|122=" + before.substr(before.find("|52=") + 4, STAMP)));
  CHECK(p.heard("35=4|34=3|123=Y|36=5|43=Y"));
  CHECK(p.heard("35=8|34=5|43=Y|11=b"));
}
TEST("8      a request for a few messages gets just those") {
  Peer p;
  p.logon();
  for (std::string id : {"a", "b", "c", "d"}) p.order(id);
  p.got.clear();
  p.say("2", "7=3|16=4");
  CHECK(p.got.size() == 2 && p.heard("34=3|11=b") && p.heard("34=4|11=c"));
  p.got.clear();
  p.say("2", "7=40|16=0");  // we never sent that many
  CHECK(p.got.empty());
}
TEST("10a    a gap fill that comes too early shows another gap") {
  Peer p;
  p.logon();
  p.raw(p.make("4", 5, "123=Y|36=9"));
  CHECK(p.heard("35=2|7=2|16=0") && p.session().next_in == 2);
}
TEST("10b    a gap fill moves the expected number") {
  Peer p;
  p.logon();
  p.raw(p.make("4", 2, "123=Y|36=9"));
  CHECK(p.got.empty() && p.session().next_in == 9);
}
TEST("10c    an old gap fill is ignored") {
  Peer p;
  p.logon();
  p.raw(p.make("4", 2, "123=Y|36=9"));
  p.raw(p.make("4", 2, "43=Y|122=20270104-16:59:00|123=Y|36=4"));
  CHECK(p.got.empty() && p.session().next_in == 9);
}
TEST("10d    an old gap fill that isn't marked as a repeat: goodbye") {
  Peer p;
  p.logon();
  p.raw(p.make("4", 2, "123=Y|36=9"));
  p.raw(p.make("4", 2, "123=Y|36=12"));
  CHECK(p.heard("35=5") && p.hung_up() && p.session().next_in == 9);
}
TEST("10e    a gap fill can't go backwards") {
  Peer p;
  p.logon();
  p.raw(p.make("4", 2, "123=Y|36=2"));
  CHECK(p.heard("35=3|45=2|371=36|373=5") && p.session().next_in == 3);
}
TEST("11     a reset can go forwards, whatever its own number is, but never back") {
  Peer p;
  p.logon();
  p.raw(p.make("4", 50, "36=20"));
  CHECK(p.session().next_in == 20);
  p.raw(p.make("4", 1, "36=20"));
  CHECK(p.session().next_in == 20 && !p.heard("35=3"));
  p.raw(p.make("4", 1, "36=10"));
  CHECK(p.session().next_in == 20 && p.heard("35=3|371=36|373=5"));
}

// ---------- 12 and 13: saying goodbye ----------

TEST("12,13a we say goodbye, they answer, and only then we hang up") {
  Peer p;
  p.logon();
  p.event(Event::command, -1);
  CHECK(p.heard("35=5") && !p.hung_up());
  p.say("5");
  CHECK(p.hung_up() && p.got.size() == 1);
}
TEST("12     if they never answer our goodbye, hang up after ten seconds") {
  Peer p;
  p.logon();
  p.event(Event::command, -1);
  p.wait(11 * SEC);
  CHECK(p.hung_up());
}
TEST("13b    they say goodbye, we answer, and they hang up") {
  Peer p;
  p.logon();
  p.say("5");
  CHECK(p.heard("35=5") && !p.hung_up());
  p.wait(11 * SEC);
  CHECK(p.hung_up());  // or we do, if they forget
}

// ---------- 14 and 15: what's in the message ----------

TEST("14     messages with bad fields are refused, with the reason and the field") {
  struct Case {
    const char *fields, *answer;
  };
  const std::string ok = "|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00";
  for (auto [fields, answer] : std::initializer_list<Case>{
           {"11=a|999=1|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00", "35=3|371=999|373=0"},   // a: no such field
           {"11=a|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00", "35=3|371=55|373=1"},                  // b: Symbol is missing
           {"11=|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00", "35=3|371=11|373=4"},           // d: empty
           {"11=a|55=NOVA|54=7|60=20270104-17:00:00|38=100|40=2|44=20.00", "35=3|371=54|373=5"},          // e: no such side
           {"11=a|55=NOVA|54=1|60=20270104-17:00:00|38=+5|40=2|44=20.00", "35=3|371=38|373=6"},           // f: not a number
           {"11=a|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.12345", "35=3|371=44|373=6"},       // f: a price we can't hold
           {"11=a|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00|97=N", "35=3|371=97|373=14"},    // g: a header field in the body
           {"11=a|11=b|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2|44=20.00", "35=3|371=11|373=13"},    // h: twice
           {"11=a|55=NOVA|54=1|60=20270104-17:00:00|38=100|40=2", "35=j|372=D|380=5"}}) {                 // m: a limit order needs a price
    Peer p;
    p.logon();
    p.say("D", fields);
    CHECK(p.heard(answer) && p.session().next_in == 3 && p.ex.orders.size() == 1);
    if (!p.heard(answer))
      for (auto& g : p.got) std::printf("        wanted %s, got %s\n", answer, g.c_str());
  }
}
TEST("15     the fields of the body can come in any order") {
  Peer p;
  p.logon();
  p.say("D", "44=20.00|40=2|38=100|60=20270104-17:00:00|54=1|55=NOVA|11=a");
  CHECK(p.heard("35=8|150=0|11=a"));
}

// ---------- 16, 19, 20 ----------

TEST("16     what happens while they're away is kept, and sent when they come back") {
  Peer p;
  p.logon();
  p.order("a");
  p.event(Event::disconnect, p.conn);
  p.got.clear();
  // T2 sells to them in the meantime.
  auto t2 = [&](string_view type, u32 n, string_view fields) {
    Writer w;
    std::string f(fields);
    for (char& c : f)
      if (c == '|') c = SOH;
    p.event(Event::bytes, 99, w.start(type, n, "T2", "BFX", p.now.wall).body(f + SOH).finish());
  };
  p.event(Event::connect, 99);
  t2("A", 1, "98=0|108=30|554=pw2");
  t2("D", 2, "11=z|55=NOVA|54=2|60=20270104-17:00:00|38=40|40=2|44=20.00");
  CHECK(p.heard("56=T2|150=F|32=40") && !p.heard("56=T1"));
  p.connect();
  p.say("A", "98=0|108=30|554=pw");
  CHECK(p.heard("56=T1|35=A|34=4"));  // 3 is missing, so they'll ask for it
  p.say("2", "7=3|16=0");
  CHECK(p.heard("56=T1|34=3|43=Y|150=F|11=a|32=40|14=40|151=60"));
}
TEST("19     an order they weren't sure about (PossResend) isn't taken twice") {
  Peer p;
  p.logon();
  p.order("a");
  p.got.clear();
  p.order("a", "38=100|40=2|44=20.00", "97=Y|");
  CHECK(p.got.empty() && p.ex.orders.size() == 2);
  p.order("a");  // the same name without that mark is a mistake
  CHECK(p.heard("150=8|58=Duplicate order") && p.ex.orders.size() == 2);
}
TEST("20     both sides miss something: answer their request first, then ask") {
  Peer p;
  p.logon();
  p.order("a");
  p.got.clear();
  p.raw(p.make("2", 9, "7=2|16=0"));
  CHECK(p.got.size() == 2 && p.got[0].find("|11=a|") != std::string::npos && p.got[1].find("|35=2|") != std::string::npos);
  CHECK(p.session().next_in == 3);
}

// ---------- the side that calls (1B) ----------

TEST("1B     the caller says hello, and trades only after the answer") {
  Session s;
  s.me = "T1", s.peer = "BFX", s.password = "pw";
  Outbox out;
  Time t{0, NOON};
  s.dial(1, t, out);
  s.send('D', "11=a\x01", t, out);
  CHECK(out.items.size() == 1 && pipes(out.data(out.items[0])).find("|35=A|") != std::string::npos);
  Writer w;
  Msg m;
  parse(w.start("A", 1, "BFX", "T1", NOON).put(tag::EncryptMethod, '0').put(tag::HeartBtInt, 30).finish(), m);
  s.receive(m, t, out, [](const Msg&) { return Verdict{}; });
  CHECK(s.state == Session::up && out.items.size() == 2 && pipes(out.data(out.items[1])).find("|34=2|") != std::string::npos);
}
TEST("1B     if the answer isn't a Logon, or never comes, the caller hangs up") {
  for (bool answer : {true, false}) {
    Session s;
    s.me = "T1", s.peer = "BFX";
    Outbox out;
    Time t{0, NOON};
    s.dial(1, t, out);
    if (answer) {
      Writer w;
      Msg m;
      parse(w.start("5", 1, "BFX", "T1", NOON).finish(), m);
      s.receive(m, t, out, [](const Msg&) { return Verdict{}; });
    } else {
      CHECK(s.deadline() == 10 * SEC);
      s.tick({10 * SEC, NOON + 10 * SEC}, out);
    }
    CHECK(s.state == Session::down && out.items.back().close);
  }
}

#ifdef BREAKFIX_BUGS
int main() { return plant_bugs(); }
#else
int main() { return run_tests(); }
#endif
