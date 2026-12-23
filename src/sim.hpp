// A whole small world in one thread: an exchange, its clients, the network between them, their disks and their clocks.
// Every bit of chance comes from one seed, so a run that goes wrong can be repeated exactly.
#pragma once
#include <cstdlib>
#include <deque>
#include <memory>
#include <queue>

#include "rules.hpp"

namespace bf {

// splitmix64. Never draw two numbers in one expression: C++ doesn't say which comes first, and compilers disagree.
struct Rng {
  u64 s;
  u64 next() {
    u64 z = (s += 0x9E37'79B9'7F4A'7C15);
    z = (z ^ (z >> 30)) * 0xBF58'476D'1CE4'E5B9;
    z = (z ^ (z >> 27)) * 0x94D0'49BB'1331'11EB;
    return z ^ (z >> 31);
  }
  i64 below(i64 n) { return i64(next() % u64(n)); }
  i64 between(i64 a, i64 b) { return a + below(b - a + 1); }
  bool one_in(i64 n) { return below(n) == 0; }
};

// ---------- what can go wrong ----------

struct Fault {
  enum Kind : u8 { cut, unplug, freeze, flip, crash, pause, clock, slow_disk, stranger, logout, rot, COUNT };
  i64 at = 0;
  Kind kind = cut;
  int who = 1;   // 0 is the exchange, 1 and up are the clients
  i64 size = 0;  // for how long, or how far
  u64 dice = 0;  // everything else about it that is left to chance
};

inline constexpr const char* FAULT_NAMES[] = {"cut", "unplug", "freeze", "flip", "crash", "pause", "clock", "slow_disk", "stranger", "logout", "rot"};

struct Plan {  // everything a run depends on
  u64 seed = 0;
  int clients = 2;
  i64 beat = 10 * SEC, storm = 60 * SEC, pace = 300 * MS, distance = MS, disk = MS;
  std::vector<Fault> faults;

  static Plan from(u64 seed) {
    Rng r{mix(1, seed)};
    Plan p;
    p.seed = seed;
    p.clients = int(r.between(2, 4));
    constexpr i64 beats[] = {2, 5, 10, 30};
    p.beat = beats[r.below(4)] * SEC;
    p.storm = r.between(20, 80) * SEC;
    p.pace = r.between(50, 1000) * MS;
    p.distance = r.one_in(3) ? r.between(5, 60) * MS : r.between(50, 2000) * 1000;
    p.disk = r.one_in(3) ? r.between(2, 20) * MS : r.between(20, 500) * 1000;
    // Each run leaves out some kinds of trouble. If everything went wrong in every run, the loud faults
    // would hide the quiet ones. (Swarm testing: Groce et al., 2012.)
    std::vector<Fault::Kind> kinds;
    for (int k = 0; k < Fault::COUNT; ++k)
      if (r.one_in(k == Fault::rot ? 12 : 2)) kinds.push_back(Fault::Kind(k));
    for (i64 n = kinds.empty() ? 0 : r.between(0, 14); n > 0; --n) {
      Fault f;
      f.at = r.below(p.storm);
      f.kind = kinds[std::size_t(r.below(i64(kinds.size())))];
      f.who = int(r.between(1, p.clients));
      f.dice = r.next();
      p.add(f, r);
    }
    std::stable_sort(p.faults.begin(), p.faults.end(), [](const Fault& a, const Fault& b) { return a.at < b.at; });
    return p;
  }

  // One line of text that holds the whole plan, so that a disaster can be kept in a file or put in a link.
  std::string text() const {
    std::string s = std::to_string(seed);
    for (i64 v : {i64(clients), beat, storm, pace, distance, disk}) s += "." + std::to_string(v);
    for (auto& f : faults) {
      s += std::string("~") + FAULT_NAMES[f.kind];
      for (i64 v : {f.at, i64(f.who), f.size}) s += "." + std::to_string(v);
      s += "." + std::to_string(f.dice);
    }
    return s;
  }
  static bool read(string_view s, Plan& p) {
    auto cut = [](string_view& from, char at) {
      auto i = from.find(at);
      string_view part = from.substr(0, i);
      from.remove_prefix(i == string_view::npos ? from.size() : i + 1);
      return part;
    };
    auto number = [&](string_view& from, u64& v) {
      string_view d = cut(from, '.');
      bool minus = !d.empty() && d[0] == '-';
      if (minus) d.remove_prefix(1);
      if (d.empty() || d.size() > 20) return false;
      v = 0;
      for (char c : d) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + u64(c - '0');
      }
      if (minus) v = 0 - v;
      return true;
    };
    p = Plan{};
    string_view head = cut(s, '~');
    u64 v[7];
    for (u64& x : v)
      if (!number(head, x)) return false;
    p.seed = v[0], p.clients = int(v[1]), p.beat = i64(v[2]), p.storm = i64(v[3]), p.pace = i64(v[4]), p.distance = i64(v[5]), p.disk = i64(v[6]);
    while (!s.empty()) {
      string_view one = cut(s, '~'), name = cut(one, '.');
      Fault f;
      int kind = 0;
      while (kind < Fault::COUNT && name != FAULT_NAMES[kind]) ++kind;
      if (kind == Fault::COUNT || !number(one, v[0]) || !number(one, v[1]) || !number(one, v[2]) || !number(one, f.dice)) return false;
      f.kind = Fault::Kind(kind), f.at = i64(v[0]), f.who = int(v[1]), f.size = i64(v[2]);
      p.faults.push_back(f);
    }
    auto in = [](i64 x, i64 a, i64 b) { return x >= a && x <= b; };  // it may come from a link, so trust nothing
    if (!in(p.clients, 1, 8) || !in(p.beat, SEC, 300 * SEC) || !in(p.storm, 0, 3600 * SEC) || !in(p.pace, MS, 3600 * SEC)) return false;
    if (!in(p.distance, 0, SEC) || !in(p.disk, 1000, SEC) || p.faults.size() > 500) return false;
    for (auto& f : p.faults)
      if (!in(f.at, 0, 3600 * SEC) || !in(f.who, 0, 8) || !in(f.size, -86'400 * SEC, 86'400 * SEC)) return false;
    return true;
  }

 private:
  void add(Fault f, Rng& r) {
    switch (f.kind) {
      case Fault::crash:
      case Fault::rot:
      case Fault::pause:
      case Fault::slow_disk:
      case Fault::clock:
      case Fault::logout:
        if (r.one_in(2)) f.who = 0;
        break;
      default: break;
    }
    switch (f.kind) {
      case Fault::unplug: f.size = r.between(1, 40) * SEC; break;
      case Fault::freeze: f.size = r.between(100, 15'000) * MS; break;
      case Fault::crash:
      case Fault::rot: f.size = r.between(50, 20'000) * MS; break;
      case Fault::pause: f.size = r.between(100, 30'000) * MS; break;
      case Fault::clock:
        f.size = (r.one_in(2) ? r.between(1, 50) : r.between(130, 4000)) * SEC;
        if (r.one_in(2)) f.size = -f.size;
        break;
      case Fault::slow_disk: f.size = r.between(1, 10) * SEC; break;
      default: break;
    }
    faults.push_back(f);
  }
};

struct Stats {
  u64 runs = 0, messages = 0, orders = 0, trades = 0, resent = 0, reconnects = 0, recoveries = 0, refusals = 0, garbled = 0, faults[Fault::COUNT] = {};

  void operator+=(const Stats& o) {
    runs += o.runs, messages += o.messages, orders += o.orders, trades += o.trades, resent += o.resent;
    reconnects += o.reconnects, recoveries += o.recoveries, refusals += o.refusals, garbled += o.garbled;
    for (int i = 0; i < Fault::COUNT; ++i) faults[i] += o.faults[i];
  }
  u64 all_faults() const {
    u64 n = 0;
    for (u64 f : faults) n += f;
    return n;
  }
};

struct Note {  // one line of the story, for people
  enum Kind : u8 { message, trouble, state } kind;
  enum Fate : u8 { flying, arrived, lost, damaged } fate = flying;
  int from, to;  // 0 is the exchange, -1 is nobody in particular
  i64 at, until;
  std::string text;  // a FIX message, or a few words
};

// ---------- the world ----------

class World {
 public:
  static constexpr i64 OPENING = 1'799'073'000 * SEC;  // Monday 4 January 2027, 9:30 in New York

  Plan plan;
  Stats stats;
  std::string wrong, detail;  // the first rule that was broken, or empty
  i64 now = 0;
  std::vector<Note>* notes = nullptr;
  bool endless = false;  // the messages never stopped

  explicit World(Plan p) : plan(std::move(p)), net{mix(2, plan.seed)}, work{mix(3, plan.seed)}, luck{mix(4, plan.seed)} {
    nodes.resize(std::size_t(plan.clients) + 1);
    police.resize(nodes.size() * 2);
    newest.assign(nodes.size(), -1);
    for (int n = 0; n <= plan.clients; ++n) boot(n);
    for (int n = 1; n <= plan.clients; ++n) push(net.between(1, 500) * MS, work_due, n);
    for (std::size_t i = 0; i < plan.faults.size(); ++i) push(plan.faults[i].at, trouble_due, int(i));
    stats.runs = 1;
  }

  // Runs the storm, lets things settle, then checks every rule. True if nothing was broken.
  bool run() {
    most = steps + 50'000 + 2'000 * u64(plan.storm / SEC);  // a healthy run needs less than half of this
    advance(plan.storm);
    calm();
    i64 limit = plan.storm + 14 * plan.beat + 120 * SEC;
    while (wrong.empty() && !settled() && step(limit)) {}
    if (over) return wrong.empty();
    if (wrong.empty() && !settled()) fail("the sessions never recovered");
    draining = true;
    while (wrong.empty() && step(NEVER)) {}
    if (wrong.empty()) check();
    return wrong.empty();
  }

  void advance(i64 until) {
    while (wrong.empty() && step(until)) {}
    now = std::max(now, until);
  }

  void calm() {  // the storm is over: clocks are put right and disks are fast again
    calmed = true;
    for (int n = 0; n <= plan.clients; ++n) {
      Node& x = nodes[std::size_t(n)];
      if (x.clock) tell(n, "the clock is right again");
      x.clock = 0, x.slow = 0;
    }
  }

  void strike(const Fault& f) {
    ++stats.faults[f.kind];
    Rng dice{f.dice};
    int n = std::min(f.who, plan.clients);
    Node& x = nodes[std::size_t(n)];
    Wire* w = n > 0 && x.wire >= 0 ? &wires[std::size_t(x.wire)] : nullptr;
    switch (f.kind) {
      case Fault::cut:
        tell(n, "the connection breaks");
        if (w) cut(*w);
        break;
      case Fault::unplug:  // nobody is told: both ends just stop hearing from each other
        tell(n, "the cable is pulled out for " + seconds(f.size));
        x.unplugged = now + f.size;
        if (w) lose(*w);
        break;
      case Fault::freeze:
        tell(n, "the network stands still for " + seconds(f.size));
        if (w) w->frozen = now + f.size;
        break;
      case Fault::flip:
        tell(n, "one bit will be flipped on the way");
        if (w) ++w->flips[dice.below(2)];
        break;
      case Fault::crash:
        if (dice.one_in(2)) crash(n, f.size, dice);
        else x.doomed = f.size, x.doom = dice;  // wait for the worst moment: the middle of a save
        break;
      case Fault::rot:  // the disk loses one bit of something it stored long ago. It's noticed at the next start. Damage to the
                        // very last save would look the same as a crash in the middle of it, so that is left alone
        if (!x.on || !x.last_save) break;
        flip_bit(x.disk, std::size_t(dice.below(i64(x.last_save) * 8)));
        x.rotten = true;
        crash(n, f.size, dice);
        break;
      case Fault::pause:
        tell(n, "stops responding for " + seconds(f.size));
        x.frozen = std::max(x.frozen, now + f.size);
        break;
      case Fault::clock:
        tell(n, "the clock jumps " + seconds(f.size));
        if (!calmed) x.clock = f.size;
        break;
      case Fault::slow_disk:
        tell(n, "the disk slows down for " + seconds(f.size));
        x.slow = now + f.size;
        break;
      case Fault::stranger: visit(dice); break;
      case Fault::logout: {
        tell(n, "logs out");
        Command bye{.what = Command::leave};
        if (x.on) x.inbox.push_back({Event::command, -1, std::string(bye.bytes())}), run_node(n);
        break;
      }
      case Fault::COUNT: break;
    }
  }

  // Is everyone back, with nothing on its way and nothing missing?
  bool settled() const {
    for (std::size_t n = 0; n < nodes.size(); ++n) {
      const Node& x = nodes[n];
      if (!x.on || x.saving || !x.inbox.empty() || now < x.frozen) return false;
      if (n == 0) continue;
      const Session &a = x.tr->session, &b = nodes[0].ex->sessions[n - 1];
      if (a.state != Session::up || b.state != Session::up || a.conn != b.conn || a.waiting || b.waiting) return false;
      if (a.next_out != b.next_in || b.next_out != a.next_in) return false;
    }
    return true;
  }

  const Exchange* exchange() const { return nodes[0].ex.get(); }
  const Trader* client(int n) const { return nodes[std::size_t(n)].tr.get(); }
  bool is_on(int n) const { return nodes[std::size_t(n)].on; }
  bool stopped() const { return over; }  // someone refused to start

  u64 digest() const {
    u64 h = 0;
    for (auto& n : nodes) h = mix(h, n.ex ? n.ex->digest() : n.tr ? n.tr->digest() : 0);
    return h;
  }

  // One number for the whole run. If a single message was different anywhere, so is this.
  u64 fingerprint() const { return mix(mix(plan.seed, digest()), stats.messages); }

  void fail(std::string why, std::string more = "") {
    if (wrong.empty()) wrong = std::move(why), detail = std::move(more);
  }

 private:
  enum What : u8 { arrival, saved, wake, dial_due, dial_fails, work_due, trouble_due, doom_due, restart };
  struct Due {
    i64 at;
    u64 order;
    What what;
    int a;
    u32 b;
    bool operator>(const Due& o) const { return at != o.at ? at > o.at : order > o.order; }
  };
  struct Input {
    Event::Kind kind;
    int wire;
    std::string data;
  };
  struct Chunk {  // some bytes on their way, or the news that the connection opened or closed
    Event::Kind kind;
    std::string data;
    int note = -1;
  };
  struct Node {
    std::unique_ptr<Exchange> ex;
    std::unique_ptr<Trader> tr;
    bool on = false, saving = false, dialing = false, rotten = false;
    u32 life = 0;        // goes up with every crash, so that what was planned before it can be recognised
    i64 frozen = 0, clock = 0, slow = 0, unplugged = 0, alarm = NEVER;
    i64 born = 0;        // when this computer was switched on. Its own timers count from there
    std::size_t last_save = 0;  // where the last finished save began. Nothing on the disk vouches for what comes after this
    i64 doomed = 0;      // if not 0: crash during the next save, and stay down this long
    Rng doom{0};
    int wire = -1;       // a client's current connection
    std::deque<Input> inbox;
    std::string disk, unsaved;
    Outbox out;
  };
  struct Wire {          // one TCP connection. Direction 0 goes to the exchange, direction 1 to the client
    int id = 0, client = -1;  // client is -1 for a stranger
    bool open[2] = {true, true};  // is the receiving end of that direction still open?
    bool dead = false;   // whatever is sent now is lost
    bool answered = false;  // has the client heard that it's connected?
    i64 frozen = 0, last[2] = {0, 0};
    int flips[2] = {0, 0};
    std::deque<Chunk> way[2];
  };

  Rng net, work, luck;
  std::vector<Node> nodes;
  std::deque<Wire> wires;
  std::vector<Police> police;
  std::vector<int> newest;  // the connection that each client opened last
  std::priority_queue<Due, std::vector<Due>, std::greater<>> agenda;
  u64 order = 0, steps = 0, most = ~u64(0);
  bool draining = false, calmed = false, over = false;

  void push(i64 at, What what, int a, u32 b = 0) { agenda.push({at, order++, what, a, b}); }

  bool step(i64 until) {
    if (over || agenda.empty() || agenda.top().at > until) return false;
    Due d = agenda.top();
    agenda.pop();
    now = d.at;
    if (++steps > most) endless = true, fail("the two sides kept each other busy for ever");
    Node& x = nodes[d.what == arrival || d.what == trouble_due ? 0 : std::size_t(d.a)];
    switch (d.what) {
      case arrival: arrive(d.a, int(d.b)); break;
      case saved:
        if (d.b != x.life) break;
        x.last_save = x.disk.size();
        x.disk += x.unsaved;
        x.unsaved.clear();
        x.saving = false;
        release(d.a);
        run_node(d.a);
        break;
      case wake:
        if (d.b != x.life) break;
        x.alarm = NEVER;
        run_node(d.a);
        break;
      case dial_due:
        if (d.b == x.life) dial(d.a);
        break;
      case dial_fails:  // nobody answered, so stop waiting and try again
        if (x.wire == int(d.b) && !wires[d.b].answered) shut(d.a, x.wire);
        break;
      case work_due: type_something(d.a); break;
      case trouble_due: strike(plan.faults[std::size_t(d.a)]); break;
      case doom_due:
        if (d.b == x.life && x.doomed) crash(d.a, x.doomed, x.doom);
        break;
      case restart: boot(d.a); break;
    }
    return true;
  }

  // ---------- running a node ----------

  Time clock(int n) const {
    const Node& x = nodes[std::size_t(n)];
    return {now - x.born, OPENING + now + x.clock};
  }

  void feed(int n, const Event& e) {
    Node& x = nodes[std::size_t(n)];
    journal::add(x.unsaved, e, x.disk.size());
    x.ex ? x.ex->apply(e, x.out) : x.tr->apply(e, x.out);
  }

  // One turn of a node's loop, the same as in the real program: take everything that has arrived, look at the timers,
  // write it all to disk, and only then send the answers.
  void run_node(int n) {
    Node& x = nodes[std::size_t(n)];
    if (!x.on || x.saving) return;
    if (now < x.frozen) return set_alarm(n, x.frozen);
    bool busy = false;
    for (; !x.inbox.empty(); x.inbox.pop_front(), busy = true) feed(n, {x.inbox.front().kind, x.inbox.front().wire, clock(n), x.inbox.front().data});
    i64 due = x.ex ? x.ex->deadline() : x.tr->deadline();
    if (due != NEVER) due += x.born;
    if (due <= now && !draining) feed(n, {Event::tick, -1, clock(n), {}}), busy = true;
    if (!busy) return set_alarm(n, due);
    x.saving = true;
    bool early = bug(Bug::sends_before_disk) && n == 0;
    if (bug(Bug::heartbeats_skip_disk)) early = std::all_of(x.out.items.begin(), x.out.items.end(), [&](auto& i) {
      auto d = x.out.data(i);
      auto p = d.find("\x01" "35=");
      return i.close || (p != string_view::npos && is_admin(d.substr(p + 4, 1)));
    });
    if (early) release(n);
    i64 takes = now < x.slow ? net.between(200, 2000) * MS : net.between(plan.disk / 2, plan.disk * 2);
    push(now + takes, saved, n, x.life);
    if (x.doomed) push(now + x.doom.below(takes), doom_due, n, x.life);
  }

  void set_alarm(int n, i64 at) {
    Node& x = nodes[std::size_t(n)];
    if (at >= x.alarm || at == NEVER || draining) return;
    x.alarm = at;
    push(at, wake, n, x.life);
  }

  void release(int n) {
    Node& x = nodes[std::size_t(n)];
    for (auto& i : x.out.items) i.close ? shut(n, i.conn) : transmit(n, i.conn, x.out.data(i));
    x.out.clear();
  }

  void boot(int n) {
    Node& x = nodes[std::size_t(n)];
    std::vector<Member> members;
    for (int i = 1; i <= plan.clients; ++i) members.push_back({"T" + std::to_string(i), "secret" + std::to_string(i)});
    if (n == 0) x.ex = std::make_unique<Exchange>("BFX", members);
    else x.tr = std::make_unique<Trader>(members[std::size_t(n) - 1].name, "BFX", members[std::size_t(n) - 1].password, plan.beat);
    journal::End end = journal::replay(x.disk, [&](const Event& e) {
      x.ex ? x.ex->apply(e, x.out) : x.tr->apply(e, x.out);
      x.out.clear();  // all of this was sent long ago, or never promised to anyone
    });
    if (end.damaged && !bug(Bug::guesses)) {
      tell(n, "won't start: its journal is damaged");
      ++stats.refusals;
      over = true;  // a person has to look at this. Stopping is the right thing to do, so the run counts as good
      if (!x.rotten) fail("it refused to start with a good journal");
      return;
    }
    if (x.rotten && !end.damaged) fail("damage to the journal went unnoticed");
    if (!bug(Bug::keeps_torn_tail)) x.disk.resize(end.at);
    x.on = true;
    if (!x.disk.empty()) {
      ++stats.recoveries;
      tell(n, "is back, and has read its journal");
    }
    if (bug(Bug::forgets_restart)) x.ex ? x.ex->apply({Event::start, -1, clock(n), {}}, x.out) : x.tr->apply({Event::start, -1, clock(n), {}}, x.out);
    else x.inbox.push_back({Event::start, -1, {}});
    run_node(n);
    if (n > 0) redial(n);
  }

  void crash(int n, i64 downtime, Rng& dice) {
    Node& x = nodes[std::size_t(n)];
    if (!x.on) return;
    tell(n, (x.saving ? "crashes in the middle of saving, and stays down for " : "crashes, and stays down for ") + seconds(downtime));
    x.on = x.saving = x.dialing = false;
    x.doomed = 0;
    ++x.life;
    x.alarm = NEVER;
    x.wire = -1;
    x.inbox.clear();
    x.out.clear();
    x.ex.reset();
    x.tr.reset();
    // Some of what wasn't saved yet may have reached the disk anyway: perhaps half a record, perhaps with a hole in it
    // because the disk wrote the parts in another order, perhaps with rubbish behind it.
    std::string tail = x.unsaved.substr(0, std::size_t(dice.below(i64(x.unsaved.size()) + 1)));
    if (tail.size() > 1 && dice.one_in(3)) {
      std::size_t a = std::size_t(dice.below(i64(tail.size()))), b = std::size_t(dice.between(1, 200));
      for (std::size_t i = a; i < tail.size() && i < a + b; ++i) tail[i] = 0;
    }
    if (dice.one_in(3)) {
      char rubbish = char(dice.one_in(2) ? 0 : dice.below(256));
      tail.append(std::size_t(dice.between(1, 100)), rubbish);
    }
    x.disk += tail;
    x.unsaved.clear();
    i64 how = dice.below(3);
    if (how == 0) x.born = now + downtime - dice.below(100 * SEC);  // the whole computer restarted, and so did its timers
    for (auto& w : wires) {
      if (n > 0 ? w.client != n || !w.open[1] : !w.open[0]) continue;
      w.open[n == 0 ? 0 : 1] = false;
      if (how == 0) lose(w);  // the whole machine lost power, so nobody says goodbye
      else {
        if (how == 1) empty(w);
        post(w, n == 0 ? 1 : 0, {Event::disconnect, {}});
      }
    }
    push(now + downtime, restart, n);
  }

  // ---------- the network ----------

  void post(Wire& w, int dir, Chunk c) {
    i64 at = std::max(w.last[dir], now + plan.distance + net.below(plan.distance / 2 + 1));
    w.last[dir] = at;
    w.way[dir].push_back(std::move(c));
    push(at, arrival, w.id, u32(dir));
  }

  void arrive(int id, int dir) {
    Wire& w = wires[std::size_t(id)];
    if (now < w.frozen) return push(w.frozen, arrival, id, u32(dir));
    if (w.way[dir].empty()) return;  // it was lost on the way
    Chunk c = std::move(w.way[dir].front());
    w.way[dir].pop_front();
    int n = dir == 0 ? 0 : w.client;
    bool heard = n >= 0 && w.open[dir] && nodes[std::size_t(n)].on;
    if (c.note >= 0 && notes) {
      Note& note = (*notes)[std::size_t(c.note)];
      note.until = now;
      if (!heard) note.fate = Note::lost;
      else if (note.fate == Note::flying) note.fate = Note::arrived;
    }
    if (!heard) return;
    Node& x = nodes[std::size_t(n)];
    if (c.kind == Event::connect && dir == 1) w.answered = true;
    if (c.kind == Event::disconnect) {
      w.open[dir] = false;
      if (n > 0 && x.wire == id) x.wire = -1, redial(n);
    }
    x.inbox.push_back({c.kind, id, std::move(c.data)});
    run_node(n);
  }

  void transmit(int n, int id, string_view bytes) {
    Wire& w = wires[std::size_t(id)];
    int dir = n == 0 ? 1 : 0;
    ++stats.messages;
    int note = -1;
    if (w.client > 0) {
      Msg m;
      if (next_frame(bytes).what != Frame::ok || !parse(bytes, m)) return fail("a message was sent that can't be read");
      if (m.yes(tag::PossDupFlag)) ++stats.resent;
      if (const char* why = police[std::size_t(w.client * 2 + dir)].hear(m, w.id == newest[std::size_t(w.client)])) fail(why);
      if (notes) {
        note = int(notes->size());
        notes->push_back({Note::message, Note::flying, n, n == 0 ? w.client : 0, now, now + plan.distance, std::string(bytes)});
      }
    }
    if (w.dead) {
      if (note >= 0) (*notes)[std::size_t(note)].fate = Note::lost;
      return;
    }
    std::string data(bytes);
    if (w.flips[dir] > 0) {
      --w.flips[dir];
      ++stats.garbled;
      flip_bit(data, std::size_t(net.below(i64(data.size()) * 8)));
      if (note >= 0) (*notes)[std::size_t(note)].fate = Note::damaged;
    }
    // TCP keeps the order but not the edges: one message can arrive in several pieces.
    for (std::size_t from = 0; from < data.size();) {
      std::size_t rest = data.size() - from, take = net.one_in(4) ? std::size_t(net.between(1, i64(rest))) : rest;
      post(w, dir, {Event::bytes, data.substr(from, take), take == rest ? note : -1});
      from += take;
    }
  }

  void shut(int n, int id) {  // this end hangs up. The other end hears about it after everything that was sent before
    Wire& w = wires[std::size_t(id)];
    int mine = n == 0 ? 0 : 1;
    if (!w.open[mine]) return;
    w.open[mine] = false;
    if (notes) notes->push_back({Note::state, Note::arrived, n, w.client, now, now, w.client < 0 ? "hangs up on the stranger" : "hangs up"});
    if (!w.dead) post(w, 1 - mine, {Event::disconnect, {}});
    if (n > 0) nodes[std::size_t(n)].wire = -1, redial(n);
  }
  void empty(Wire& w) {  // whatever is on its way never arrives
    for (auto& way : w.way) {
      if (notes)
        for (auto& c : way)
          if (c.note >= 0) (*notes)[std::size_t(c.note)].fate = Note::lost;
      way.clear();
    }
  }
  void lose(Wire& w) { empty(w), w.dead = true; }  // and neither does anything after it
  void cut(Wire& w) {
    lose(w);
    for (int dir : {0, 1}) post(w, dir, {Event::disconnect, {}});
  }

  void redial(int n) {
    Node& x = nodes[std::size_t(n)];
    if (x.dialing || draining || !x.on) return;
    x.dialing = true;
    push(now + net.between(200, 2500) * MS, dial_due, n, x.life);
  }
  void dial(int n) {
    Node& x = nodes[std::size_t(n)];
    x.dialing = false;
    if (!x.on || x.wire >= 0 || draining) return;
    if (now < x.frozen || now < x.unplugged || !nodes[0].on) return redial(n);
    ++stats.reconnects;
    Wire& w = plug_in(n);
    post(w, 0, {Event::connect, {}});
    post(w, 1, {Event::connect, {}});
    push(now + 5 * SEC, dial_fails, n, u32(w.id));
  }

  Wire& plug_in(int n) {
    Wire& w = wires.emplace_back();
    w.id = int(wires.size()) - 1;
    w.client = n;
    if (n > 0) nodes[std::size_t(n)].wire = newest[std::size_t(n)] = w.id;
    return w;
  }

  void visit(Rng& dice) {  // someone who doesn't belong here
    tell(0, "a stranger connects and sends rubbish");
    Wire& w = plug_in(-1);
    w.open[1] = false;
    post(w, 0, {Event::connect, {}});
    std::string junk;
    Writer m;
    i64 t = OPENING + now;
    switch (dice.below(6)) {
      case 0: for (i64 i = dice.between(1, 3000); i--;) junk += char(dice.below(256)); break;
      case 1: junk = m.start("A", 1, "T1", "BFX", t).put(tag::EncryptMethod, '0').put(tag::HeartBtInt, 30).put(tag::Password, "guess").finish(); break;
      case 2: junk = m.start("D", 5, "T1", "BFX", t).put(tag::ClOrdID, "T1-0").put(tag::OrderQty, 1'000'000).finish(); break;
      case 3: junk = "8=FIX.4.4\x01" "9=99999999\x01" "35=A\x01"; break;
      case 4: junk = std::string(m.start("A", 1, "T2", "BFX", t).put(tag::HeartBtInt, 30).finish()).substr(0, 40); break;  // and then silence
      case 5: junk = "GET / HTTP/1.1\r\nHost: exchange\r\n\r\n"; break;
    }
    post(w, 0, {Event::bytes, std::move(junk)});
    if (dice.one_in(2)) post(w, 0, {Event::disconnect, {}});
  }

  // ---------- the people at the keyboards ----------

  void type_something(int n) {
    if (now >= plan.storm) return;
    push(now + work.between(plan.pace / 4, plan.pace * 7 / 4), work_due, n);
    Node& x = nodes[std::size_t(n)];
    Command c;
    c.side = work.one_in(2) ? BUY : SELL;
    c.sym = u8(work.below(SHARE_COUNT));
    c.qty = u32(work.between(1, 20) * 10);
    c.px = 20 * PX + work.between(-6, 6) * Book::TICK;
    if (work.one_in(12)) c.now_or_never = 1;
    if (work.one_in(20)) c.px = 0;
    if (work.one_in(40)) c.px = 99 * PX;  // outside the limits, so it will be rejected
    if (work.one_in(80)) c.sym = SHARE_COUNT;  // no such share
    if (work.one_in(3)) {
      c.what = Command::cancel;
      c.which = u32(work.next() >> 40);  // which one is decided below
    }
    if (!x.on) return;  // the computer is down, so nothing they type gets anywhere
    if (c.what == Command::cancel) {
      auto n_orders = u32(x.tr->orders.size());
      if (!n_orders) return;
      c.which = n_orders - 1 - c.which % std::min(n_orders, 12u);
    }
    x.inbox.push_back({Event::command, -1, std::string(c.bytes())});
    run_node(n);
  }

  // ---------- at the end ----------

  void check() {
    const Exchange& ex = *nodes[0].ex;
    stats.orders = ex.orders.size() - 1;
    stats.trades = ex.trades;
    std::vector<const Trader*> traders;
    for (int n = 1; n <= plan.clients; ++n) traders.push_back(client(n));
    if (Problem p = compare(ex, traders); !p.what.empty()) return fail(p.what, p.where);

    // Read every journal once more. It has to lead to the same place, and the trades have to be the ones the slow engine makes.
    for (std::size_t n = 0; n < nodes.size(); ++n) {
      Node& x = nodes[n];
      std::unique_ptr<Exchange> e2;
      std::unique_ptr<Trader> t2;
      Tape tape;
      Outbox nowhere;
      if (n == 0) {
        std::vector<Member> members;
        for (auto& s : ex.sessions) members.push_back({s.peer, s.password});
        e2 = std::make_unique<Exchange>("BFX", members);
        e2->tape = &tape;
      } else t2 = std::make_unique<Trader>(x.tr->session.me, "BFX", x.tr->session.password, plan.beat);
      journal::replay(x.disk, [&](const Event& e) {
        e2 ? e2->apply(e, nowhere) : t2->apply(e, nowhere);
        nowhere.clear();
      });
      if (e2 ? e2->digest() != ex.digest() : t2->digest() != x.tr->digest()) return fail("reading the journal again gave a different result");
      if (e2 && match_slowly(e2->orders, tape.ops) != tape.trades) return fail("the wrong orders were matched");
    }
  }

  // ---------- the story ----------

  void tell(int n, std::string text) {
    if (notes) notes->push_back({Note::trouble, Note::arrived, n, -1, now, now, std::move(text)});
  }
  static void flip_bit(std::string& s, std::size_t bit) { s[bit / 8] ^= char(1 << (bit % 8)); }
  static std::string seconds(i64 ns) {
    i64 tenths = ns / (100 * MS);
    return (tenths < 0 ? "-" : "") + std::to_string(std::abs(tenths) / 10) + "." + std::to_string(std::abs(tenths) % 10) + " s";
  }
};

}  // namespace bf
