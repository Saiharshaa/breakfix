// breakfix: the exchange and its clients as real programs, plus tools to read and compare their journals.
#include <csignal>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>

#include "host.hpp"
#include "rules.hpp"
#include "story.hpp"

using namespace bf;

namespace {

const char* USAGE = R"(breakfix serve --members FILE [--journal exchange.log] [--port 9880] [--address 127.0.0.1] [--room ORDERS]
    Run the exchange. FILE has a name and a password on each line. --room sets memory aside for this many orders
    before it opens, so that none of them has to wait for any.
breakfix trade NAME [--journal NAME.log] [--port 9880] [--host 127.0.0.1] [--auto ORDERS]
    Trade by hand, or let it send this many random orders. The password comes from BREAKFIX_PASSWORD.
breakfix check --members FILE exchange.log NAME.log...
    Compare everyone's own record of the day. Run it when all programs have stopped.
breakfix show FILE [--last 40]
    Print a journal, message by message.
)";

volatile std::sig_atomic_t stop = 0;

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
  std::string get(const char* name, const std::string& otherwise = "") const {
    auto i = named.find(name);
    return i == named.end() ? otherwise : i->second;
  }
  i64 num(const char* name, i64 otherwise) const {
    u64 v = u64(otherwise);
    if (named.count(name) && !read_uint(get(name), v)) fail(std::string("--") + name + " needs a number");
    return i64(v);
  }
  [[noreturn]] static void fail(const std::string& why) {
    std::fprintf(stderr, "%s\n", why.c_str());
    std::exit(2);
  }
};

bool good_name(const std::string& s) {  // it becomes part of every order's name, which may have 20 characters
  return !s.empty() && s.size() <= 10 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c); });
}

std::vector<Member> read_members(const std::string& path) {
  std::ifstream in(path);
  if (!in) Args::fail("Can't read the members from " + (path.empty() ? "--members" : path));
  std::vector<Member> all;
  for (std::string line; std::getline(in, line);) {
    std::istringstream words(line);
    Member m;
    if (!(words >> m.name >> m.password) || m.name[0] == '#') continue;
    if (!good_name(m.name)) Args::fail("A member's name has 1 to 10 letters or digits. This one doesn't: " + m.name);
    all.push_back(m);
  }
  if (all.empty()) Args::fail("There are no members in " + path);
  return all;
}

int serve(const Args& a) {
  Exchange ex("BFX", read_members(a.get("members")));
  auto start = read_clocks();
  Host<Exchange> host(ex, a.get("journal", "exchange.log"), a.get("sync", "yes") == "yes");
  if (host.replayed) std::fprintf(stderr, "Read %llu events in %.1f ms: %zu orders, %llu trades.\n", (unsigned long long)host.replayed, double(read_clocks().mono - start.mono) / MS, ex.orders.size() - 1, (unsigned long long)ex.trades);
  if (i64 room = a.num("room", 0)) ex.reserve(ex.orders.size() + std::size_t(room));
  host.listen(a.get("address", "127.0.0.1"), int(a.num("port", 9880)));
  std::fprintf(stderr, "The exchange is open on port %lld.\n", (long long)a.num("port", 9880));
  while (!stop) host.turn(SEC);

  std::fprintf(stderr, "Closing.\n");
  host.feed(Event::command, -1);  // say goodbye to everyone, and give them a moment to answer
  i64 limit = read_clocks().mono + 3 * SEC;
  auto anyone = [&] { return std::any_of(ex.sessions.begin(), ex.sessions.end(), [](const Session& s) { return s.conn >= 0; }); };
  do host.turn(100 * MS);
  while (anyone() && read_clocks().mono < limit);
  return 0;
}

// ---------- a client ----------

const char* status_name(const Trader::Mine& o) {
  switch (o.status) {
    case 'A': return "sent, no answer yet";
    case '0': return o.cancelling ? "waiting, cancel asked" : "waiting";
    case '1': return o.cancelling ? "partly done, cancel asked" : "partly done";
    case '2': return "done";
    case '4': return "cancelled";
    default: return "refused";
  }
}

void list_orders(const Trader& tr) {
  for (std::size_t i = 0; i < tr.orders.size(); ++i) {
    auto& o = tr.orders[i];
    std::printf("  %3zu  %-4s %6u %-4s at %7.2f  %6u done  %s\n", i, o.side == BUY ? "buy" : "sell", o.qty, o.sym < SHARE_COUNT ? std::string(SHARES[o.sym]).c_str() : "?", double(o.px) / double(PX), o.cum, status_name(o));
  }
}

bool read_command(const std::string& line, Command& c, std::string& why) {
  std::istringstream in(line);
  std::string verb, share, price;
  in >> verb;
  if (verb == "cancel") return c.what = Command::cancel, bool(in >> c.which) || (why = "Which one? Try: cancel 3", false);
  if (verb == "quit") return c.what = Command::leave, true;
  why = "Try: buy 100 NOVA 20.00, sell 50 ORCA, cancel 3, orders, quit";
  if (verb != "buy" && verb != "sell") return false;
  c.side = verb == "buy" ? BUY : SELL;
  if (!(in >> c.qty >> share)) return false;
  c.sym = u8(std::find(std::begin(SHARES), std::end(SHARES), share) - std::begin(SHARES));
  if (c.sym == SHARE_COUNT) {
    why = "The shares here are:";
    for (auto s : SHARES) why.append(" ").append(s);
    return false;
  }
  return !(in >> price) || read_price(price, c.px);
}

int trade(const Args& a) {
  if (a.plain.size() != 1) return std::fputs(USAGE, stderr), 2;
  std::string name = a.plain[0];
  if (!good_name(name)) Args::fail("A name has 1 to 10 letters or digits.");
  const char* password = std::getenv("BREAKFIX_PASSWORD");
  if (!password) Args::fail("Set BREAKFIX_PASSWORD first.");
  Trader tr(name, "BFX", password, a.num("beat", 30) * SEC);
  Host<Trader> host(tr, a.get("journal", name + ".log"), a.get("sync", "yes") == "yes");
  host.call(a.get("host", "127.0.0.1"), int(a.num("port", 9880)));
  auto type = [&](const Command& c) { host.feed(Event::command, -1, c.bytes()); };
  auto leave = [&] {  // log out properly, unless nobody is there
    type({.what = Command::leave});
    host.stop_calling();
    for (i64 limit = read_clocks().mono + 3 * SEC; tr.session.conn >= 0 && read_clocks().mono < limit;) host.turn(50 * MS);
    host.turn(0);
  };

  if (a.named.count("auto")) {
    std::size_t want = std::size_t(a.num("auto", 0));
    i64 pace = a.num("pace-us", 5000) * 1000, next = 0;
    std::srand(unsigned(read_clocks().mono));
    auto roll = [](int n) { return std::rand() % n; };
    for (bool finished = false; !stop && !finished;) {
      host.turn(std::clamp<i64>(next - read_clocks().mono, 0, 20 * MS));
      i64 now = read_clocks().mono;
      if (!next) next = now;
      for (int i = 0; i < 100 && next <= now && tr.orders.size() < want; ++i, next += pace) {
        type({.side = u8(roll(2)), .sym = u8(roll(SHARE_COUNT)), .qty = u32(1 + roll(20)) * 10, .px = (2000 + roll(13) - 6) * Book::TICK});
        if (roll(3) == 0) type({.what = Command::cancel, .which = u32(tr.orders.size() - 1 - std::size_t(roll(12)) % tr.orders.size())});
      }
      if (tr.orders.size() < want || now < next) continue;
      next = now + 20 * MS;
      finished = tr.session.state == Session::up && !tr.session.waiting;  // enough. Cancel what is still waiting, and leave once everything is settled
      for (std::size_t i = 0; i < tr.orders.size(); ++i) {
        auto& o = tr.orders[i];
        if (o.working() || o.status == 'A' || o.cancelling) finished = false;
        if (o.working() && !o.cancelling) type({.what = Command::cancel, .which = u32(i)});
      }
    }
    leave();
    u64 bought = 0;
    for (auto& o : tr.orders) bought += o.cum;
    std::printf("%s: %zu orders, %llu shares traded, %llu differences with the exchange\n", name.c_str(), tr.orders.size(), (unsigned long long)bought, (unsigned long long)tr.breaks);
    return stop ? 1 : 0;
  }

  // By hand.
  std::printf("You are %s. Try: buy 100 NOVA 20.00, sell 50 ORCA, cancel 3, orders, quit\n", name.c_str());
  auto state = Session::down;
  std::vector<Trader::Mine> before = tr.orders;
  std::string typed;
  for (bool open = true; open && !stop;) {
    host.turn(50 * MS);
    if (tr.session.state != state) {
      state = tr.session.state;
      if (state == Session::up) std::puts("Connected.");
      if (state == Session::down) std::puts("Not connected. Orders are kept, and sent when the line is back.");
    }
    for (std::size_t i = 0; i < tr.orders.size(); ++i) {
      auto& o = tr.orders[i];
      if (i < before.size() && o.status == before[i].status && o.cum == before[i].cum) continue;
      if (o.status != 'A') std::printf("  %zu: %s, %u of %u done\n", i, status_name(o), o.cum, o.qty);
    }
    before = tr.orders;
    std::fflush(stdout);
    pollfd keyboard{0, POLLIN, 0};
    if (poll(&keyboard, 1, 0) > 0) {
      char buf[4096];
      ssize_t n = read(0, buf, sizeof buf);
      if (n <= 0) break;
      typed.append(buf, std::size_t(n));
    }
    for (std::size_t cut; (cut = typed.find('\n')) != std::string::npos; typed.erase(0, cut + 1)) {
      std::string line = typed.substr(0, cut), why;
      Command c;
      if (line.empty()) continue;
      if (line == "orders") list_orders(tr);
      else if (!read_command(line, c, why)) std::puts(why.c_str());
      else if (c.what == Command::leave) open = false;
      else type(c);
    }
  }
  leave();
  return 0;
}

// ---------- looking back ----------

std::string slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) Args::fail("Can't read " + path);
  return {std::istreambuf_iterator<char>(in), {}};
}

template <class Node>
void replay_into(Node& node, const std::string& path) {
  Outbox nowhere;
  journal::End end = journal::replay(slurp(path), [&](const Event& e) {
    node.apply(e, nowhere);
    nowhere.clear();
  });
  if (end.damaged) Args::fail(path + " is damaged at byte " + std::to_string(end.at));
}

int check(const Args& a) {
  if (a.plain.size() < 2) return std::fputs(USAGE, stderr), 2;
  std::vector<Member> members = read_members(a.get("members"));
  Exchange ex("BFX", members);
  Tape tape;
  ex.tape = &tape;
  replay_into(ex, a.plain[0]);
  std::vector<std::unique_ptr<Trader>> traders;
  std::vector<const Trader*> list;
  for (std::size_t i = 1; i < a.plain.size(); ++i) {
    std::string name = a.plain[i].substr(a.plain[i].rfind('/') + 1);
    name = name.substr(0, name.find('.'));
    traders.push_back(std::make_unique<Trader>(name, "BFX", "", 30 * SEC));
    replay_into(*traders.back(), a.plain[i]);
    list.push_back(traders.back().get());
  }
  bool finished = true;
  for (auto& tr : traders)
    for (auto& s : ex.sessions) {
      i64 there = i64(tr->session.next_out) - s.next_in, back = i64(s.next_out) - tr->session.next_in;
      if (s.peer != tr->session.me || there < 0 || back < 0 || there + back == 0) continue;
      std::printf("%s isn't finished: %lld sent to the exchange and %lld sent back never arrived. They're sent again at the next logon.\n", s.peer.c_str(), (long long)there, (long long)back);
      finished = false;
    }
  if (!finished) return 3;
  Problem p = compare(ex, list);
  if (p.what.empty() && match_slowly(ex.orders, tape.ops) != tape.trades) p.what = "the wrong orders were matched";
  if (!p.what.empty()) return std::printf("BROKEN: %s. %s\n", p.what.c_str(), p.where.c_str()), 1;
  auto count = [](u64 n, const char* what) { return std::to_string(n) + " " + what + (n == 1 ? "" : "s"); };
  std::printf("Everyone agrees: %s, %s, nothing lost and nothing twice.\n", count(ex.orders.size() - 1, "order").c_str(), count(ex.trades, "trade").c_str());
  return 0;
}

int show(const Args& a) {
  if (a.plain.size() != 1) return std::fputs(USAGE, stderr), 2;
  std::vector<std::string> lines;
  std::map<int, Stream> streams;
  auto add = [&](const Event& e, const std::string& text) {
    char stamp[STAMP];
    put_time(stamp, e.t.wall);
    lines.push_back(std::string(stamp + 9, STAMP - 9) + (e.conn >= 0 ? "  line " + std::to_string(e.conn) : "        ") + "  " + text);
  };
  journal::End end = journal::replay(slurp(a.plain[0]), [&](const Event& e) {
    switch (e.kind) {
      case Event::start: add(e, "** started"), streams.clear(); break;
      case Event::connect: add(e, "** connected"); break;
      case Event::disconnect: add(e, "** disconnected"), streams.erase(e.conn); break;
      case Event::tick: break;
      case Event::command: {
        Command c;
        if (e.data.size() != sizeof c) add(e, "** closing");
        else if (std::memcpy(&c, e.data.data(), sizeof c); c.what == Command::order) add(e, std::string("typed: ") + (c.side == BUY ? "buy " : "sell ") + std::to_string(c.qty) + " " + (c.sym < SHARE_COUNT ? std::string(SHARES[c.sym]) : "?") + (c.px ? " at " + std::to_string(c.px / PX) + "." + std::to_string(c.px % PX / 100 + 100).substr(1) : ""));
        else add(e, c.what == Command::cancel ? "typed: cancel " + std::to_string(c.which) : "typed: quit");
        break;
      }
      case Event::bytes: {
        Stream& in = streams[e.conn];
        u64 bad = in.garbled;
        in.feed(e.data, [&](const Msg& m) {
          char head[60];
          std::snprintf(head, sizeof head, "%5u  %-15s  ", m.seq, type_name(m.type));
          add(e, std::string(m[tag::SenderCompID]) + head + describe(m));
          return true;
        });
        if (in.garbled != bad) add(e, "** something that can't be read");
      }
    }
  });
  std::size_t last = std::size_t(a.num("last", 40));
  if (lines.size() > last) std::printf("(%zu earlier lines left out, see --last)\n", lines.size() - last);
  for (std::size_t i = lines.size() - std::min(last, lines.size()); i < lines.size(); ++i) std::puts(lines[i].c_str());
  if (end.damaged) std::printf("The file is damaged at byte %zu.\n", end.at);
  return end.damaged ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGPIPE, SIG_IGN);
  for (int s : {SIGINT, SIGTERM}) std::signal(s, [](int) { stop = 1; });
  std::string what = argc > 1 ? argv[1] : "";
  Args a(argc, argv);
  if (what == "serve") return serve(a);
  if (what == "trade") return trade(a);
  if (what == "check") return check(a);
  if (what == "show") return show(a);
  std::fputs(USAGE, stderr);
  return 2;
}
