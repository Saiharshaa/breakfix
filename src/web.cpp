// The simulator behind the web page, compiled to WebAssembly. The page asks with plain functions and gets JSON back.
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "shrink.hpp"
#include "story.hpp"

using namespace bf;

namespace {

std::unique_ptr<World> world;
std::vector<Note> notes;
std::string reply;
bool ended = false;
std::size_t more = 0;  // how many messages of an endless run were left out

struct Json {  // just enough to write lists and objects
  std::string& s = reply;
  Json() { s.clear(); }
  void comma() {
    if (!s.empty() && s.back() != '[' && s.back() != '{' && s.back() != ':') s += ',';
  }
  Json& raw(string_view v) { return comma(), s += v, *this; }
  Json& num(i64 v) { return raw(std::to_string(v)); }
  Json& ms(i64 ns) { return raw(std::to_string(ns / 1000 / 1000) + "." + std::to_string(1000 + ns / 1000 % 1000).substr(1)); }
  Json& yes(bool v) { return raw(v ? "true" : "false"); }
  Json& text(string_view v) {
    comma();
    s += '"';
    for (char c : v) {
      if (c == SOH) s += '|';
      else if (c == '"' || c == '\\') s += '\\', s += c;
      else if (u8(c) < 32 || u8(c) > 126) s += '?';
      else s += c;
    }
    s += '"';
    return *this;
  }
  Json& key(const char* k) { return text(k), s += ':', *this; }
  Json& open(char c) { return comma(), s += c, *this; }
  Json& close(char c) { return s += c, *this; }
};

void plan_json(Json& j, const Plan& p) {
  j.open('{').key("text").text(p.text()).key("clients").num(p.clients).key("storm").ms(p.storm).key("faults").open('[');
  for (auto& f : p.faults) j.open('[').text(FAULT_NAMES[f.kind]).ms(f.at).num(f.kind == Fault::stranger ? 0 : std::min(f.who, p.clients)).ms(std::max<i64>(0, f.size)).close(']');
  j.close(']').close('}');
}

void finish_if_over() {
  if (!ended && (!world->wrong.empty() || world->stopped())) ended = true;
}

struct Found {
  u64 seed;  // the storm that broke, if one did
  int ran;
  std::string wrong;
};
Found search(u64 seed, int storms, Bug bug) {
  planted = bug;
  Found f{seed, 0, ""};
  for (; f.ran < storms && f.wrong.empty(); ++f.ran, ++seed) {
    World w(Plan::from(seed));
    if (!w.run()) f.wrong = w.wrong, f.seed = seed;
  }
  if (f.wrong.empty()) f.seed = seed;
  return f;
}
const char* found_json(const Found& f) {
  Json j;
  j.open('{').key("ran").num(f.ran).key("seed").num(i64(f.seed)).key("wrong").text(f.wrong);
  return j.close('}'), reply.c_str();
}

Shrinker shrink(const Plan& before, Bug bug) {
  planted = bug;
  Shrinker s(before);
  while (!s.wrong.empty() && s.round()) {}
  return s;
}
const char* shrunk_json(const Plan& before, const Shrinker& s) {
  Json j;
  j.open('{').key("tries").num(s.tries).key("wrong").text(s.wrong).key("before");
  plan_json(j, before);
  j.key("after");
  plan_json(j, s.best);
  return j.close('}'), reply.c_str();
}

}  // namespace

extern "C" {

// The list of mistakes that can be planted.
const char* bf_bugs() {
  Json j;
  j.open('[');
  for (auto& b : BUGS) j.open('[').text(b.name).text(b.title).text(b.story).close(']');
  return j.close(']'), reply.c_str();
}

const char* bf_plan_of(double seed) {
  Json j;
  return plan_json(j, Plan::from(u64(seed))), reply.c_str();
}

// Builds a world from a plan, at time zero. False if the plan makes no sense.
bool bf_open(const char* text, int bug_number) {
  Plan p;
  if (!Plan::read(text, p) || bug_number < 0 || bug_number >= int(Bug::COUNT)) return false;
  planted = Bug(bug_number);
  notes.clear();
  ended = false;
  more = 0;
  world = std::make_unique<World>(std::move(p));
  world->notes = &notes;
  return true;
}

void bf_run_to(double ms) {
  if (ended) return;
  world->advance(i64(ms * 1000) * 1000);
  finish_if_over();
}

// Runs everything: the storm, the calm after it, and the comparison at the end.
void bf_run_all() {
  world->run();
  ended = true;
  if (!world->endless || notes.size() <= 40) return;
  more = notes.size() - 40;  // they say the same thing again and again, so the beginning is enough
  notes.erase(notes.end() - std::ptrdiff_t(more), notes.end());
}

// How things are now, and everything that was said from this note on.
const char* bf_look(int from) {
  Json j;
  j.open('{').key("now").ms(more ? notes.back().until : world->now).key("more").num(i64(more)).key("over").yes(ended).key("wrong").text(world->wrong).key("detail").text(world->detail);
  j.key("settled").yes(world->settled()).key("notes").open('[');
  for (std::size_t i = std::size_t(std::max(0, from)); i < notes.size(); ++i) {
    const Note& n = notes[i];
    j.open('[').num(n.kind).num(n.fate).num(n.from).num(n.to).ms(n.at).ms(n.until);
    Msg m;
    if (n.kind == Note::message && parse(n.text, m)) j.num(m.seq).text(type_name(m.type)).text(describe(m)).yes(m.yes(tag::PossDupFlag)).text(n.text);
    else j.num(0).text("").text(n.text);
    j.close(']');
  }
  j.close(']').key("nodes").open('[');
  const Exchange* ex = world->exchange();
  for (int n = 0; n <= world->plan.clients; ++n) {
    const Trader* tr = n ? world->client(n) : nullptr;
    j.open('{').key("on").yes(world->is_on(n));
    if (n == 0 && ex) j.key("orders").num(i64(ex->orders.size()) - 1).key("trades").num(i64(ex->trades));
    if (tr) {
      const Session& s = tr->session;
      j.key("state").num(s.state).key("in").num(s.next_in).key("out").num(s.next_out).key("breaks").num(i64(tr->breaks));
      if (ex) j.key("theirIn").num(ex->sessions[std::size_t(n) - 1].next_in).key("theirOut").num(ex->sessions[std::size_t(n) - 1].next_out);
      // The last few orders: what this client has written down, and what the exchange has.
      j.key("count").num(i64(tr->orders.size())).key("orders").open('[');
      std::size_t first = tr->orders.size() > 12 ? tr->orders.size() - 12 : 0;
      for (std::size_t i = 0; i < tr->orders.size(); ++i) {
        auto& o = tr->orders[i];
        const Order* t = ex ? ex->find_order(n - 1, tr->name_of(i)) : nullptr;
        bool differs = ex && (t ? t->status != o.status || t->cum != o.cum : o.status != 'R');
        if (i < first && !differs) continue;
        j.open('[').num(i64(i)).num(o.side).num(o.qty).text(o.sym < SHARE_COUNT ? SHARES[o.sym] : "XXXX").num(o.px / 100);
        j.text({&o.status, 1}).num(o.cum).text(t ? string_view(&t->status, 1) : "-").num(t ? t->cum : 0).close(']');
      }
      j.close(']');
    }
    j.close('}');
  }
  return j.close(']').close('}'), reply.c_str();
}

// Runs up to this many storms with the planted bug, and stops at the first that breaks.
const char* bf_search(double seed, int storms, int bug_number) { return found_json(search(u64(seed), storms, Bug(bug_number))); }

// The same number that "storm run" prints. It has to be the same in a browser, on a Mac and on Linux.
const char* bf_fingerprint(int storms) {
  planted = Bug::none;
  u64 mark = 0;
  for (int i = 1; i <= storms; ++i) {
    World w(Plan::from(u64(i)));
    w.run();
    mark += w.fingerprint();
  }
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long)mark);
  return reply = hex, reply.c_str();
}

// The smallest version of this storm that still breaks with the planted bug.
const char* bf_shrink(double seed, int bug_number) {
  Plan before = Plan::from(u64(seed));
  return shrunk_json(before, shrink(before, Bug(bug_number)));
}

// One number for everything the page can ask: the plans and whole stories of these storms, and for every planted bug
// what a search finds, how small it gets, and its story. The fingerprint says that the same messages were sent. This says
// that the page is told the same about them, and it has to be the same in a browser, on a Mac and on Linux too.
const char* bf_answers(int storms) {
  u64 h = mix(0, string_view(bf_bugs()));
  for (int i = 1; i <= storms; ++i) {
    h = mix(h, string_view(bf_plan_of(i)));
    bf_open(Plan::from(u64(i)).text().c_str(), 0);
    bf_run_to(3000.5);
    h = mix(h, string_view(bf_look(0)));
    bf_run_all();
    h = mix(h, string_view(bf_look(10)));
  }
  for (int b = 1; b < int(Bug::COUNT); ++b) {
    Found f = search(1, 2000, Bug(b));
    h = mix(h, string_view(found_json(f)));
    Plan before = Plan::from(f.seed);
    Shrinker s = shrink(before, Bug(b));
    h = mix(h, string_view(shrunk_json(before, s)));
    bf_open(s.best.text().c_str(), b);
    bf_run_all();
    h = mix(h, string_view(bf_look(0)));
  }
  planted = Bug::none;
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long)h);
  return reply = hex, reply.c_str();
}

}  // extern "C"
