// One FIX session: sequence numbers, gaps, resends, heartbeats, logon and logout.
// It has no thread, socket or clock of its own. Every call says what time it is, and what it wants sent goes in the Outbox.
// Comments like (2b) are case numbers in the official session test list, now ISO 3531-3.
#pragma once
#include <algorithm>
#include <string>
#include <vector>

#include "bugs.hpp"
#include "fix.hpp"

namespace bf {

inline constexpr i64 NEVER = INT64_MAX;

// What a node wants done to its connections. Its host does it only once the journal is safely on disk.
struct Outbox {
  struct Item {
    int conn;
    bool close;
    u32 at, size;
  };
  std::vector<Item> items;
  std::string bytes;

  void send(int conn, string_view s) {
    items.push_back({conn, false, u32(bytes.size()), u32(s.size())});
    bytes.append(s);
  }
  void close(int conn) { items.push_back({conn, true, 0, 0}); }
  string_view data(const Item& i) const { return string_view(bytes).substr(i.at, i.size); }
  void clear() {
    items.clear();
    bytes.clear();
  }
};

// Sets memory aside and touches all of it, so that nobody's order has to wait while the system looks for a free page.
template <class V>
void prepare(V& v, std::size_t n) {
  std::size_t had = v.size();
  if (n > had) v.resize(n), v.resize(had);
}

// Mixes a value into a running 64-bit hash. The same on every machine, unlike std::hash.
inline u64 mix(u64 h, u64 v) {
  h = (h ^ v) * 0x9E37'79B9'7F4A'7C15;
  return h ^ (h >> 29);
}
inline u64 mix(u64 h, string_view s) {
  h = mix(h, s.size());
  for (; s.size() >= 8; s.remove_prefix(8)) {
    u64 v;
    std::memcpy(&v, s.data(), 8);
    h = mix(h, v);
  }
  u64 v = 0;
  std::memcpy(&v, s.data(), s.size());
  return mix(h, v);
}

struct Verdict {  // what the application thinks of a message. reason: a SessionRejectReason, or -1 for "fine"
  int reason = -1, tag = 0;
  const char* text = "";
};

class Session {
 public:
  // calling: we sent a Logon and wait for theirs. leaving: we said goodbye and wait for their answer.
  // left: they said goodbye, we answered, and now they should hang up.
  enum State : u8 { down, calling, up, leaving, left };

  std::string me, peer, password;
  bool check_clock = true;  // refuse a message whose SendingTime is more than two minutes off (2o)
  i64 beat = 30 * SEC;      // how long either side may stay silent

  // Survives a crash, because replaying the journal brings it back.
  u32 next_out = 1, next_in = 1;

  // Belongs to one connection.
  int conn = -1;
  State state = down;
  bool waiting = false;  // we asked for a resend and nothing useful has come since

  // ---------- connecting ----------

  void dial(int c, Time t, Outbox& out) {  // our side opened the connection (1B)
    open(c, calling, t);
    logon_seq = next_out;
    logon(t, out);
  }

  // The first message on a connection that the other side opened. The exchange has checked the name and password (1S).
  void accept(int c, const Msg& m, Time t, Outbox& out) {
    open(c, up, t);
    if (m[tag::BeginString] != "FIX.4.4") return quit("Incorrect BeginString", t, out);  // (1S.d) and the next five
    if (!m.seq) return quit("MsgSeqNum is missing", t, out);
    if (!on_time(m, t)) {
      refuse(m, {10, tag::SendingTime, "SendingTime accuracy problem"}, t, out);
      return quit("SendingTime accuracy problem", t, out);
    }
    if (m.seq < next_in && !m.yes(tag::PossDupFlag)) return too_low(m, t, out);
    if (m.bad >= 0) {
      refuse(m, {m.bad, m.bad_tag, "Bad field"}, t, out);
      return quit("Bad field in the Logon", t, out);
    }
    u64 secs = 0;
    if (!m.num(tag::HeartBtInt, secs) || secs < 1 || secs > 300) return quit("HeartBtInt must be 1 to 300 seconds", t, out);
    beat = i64(secs) * SEC;
    logon(t, out);
    greet(m, t, out);
  }

  // Someone else says they are this client. Refuse them, but find out quickly whether the old line is dead (1S.b).
  void doubt(Time t, Outbox& out) {
    if (state != up) return;
    if (!probing) probe(t, out);
    dead_at = std::min(dead_at, t.mono + 2 * SEC);
  }

  void hangup() {  // the connection is gone
    conn = -1;
    state = down;
    waiting = probing = false;
    dead_at = NEVER;
  }

  void logout(string_view why, Time t, Outbox& out) {
    if (state != up) return;
    admin("5", t, out, [&](Writer& w) {
      if (!why.empty()) w.put(tag::Text, why);
    });
    state = leaving;
    since = t.mono;
  }

  // ---------- sending ----------

  // Sends an application message and keeps it, in case the other side asks for it again.
  // If nobody is connected it still gets its number, and goes out when they come back and see the gap (16).
  u32 send(char type, string_view fields, Time t, Outbox& out) {
    u32 seq = next_out++;
    kept.push_back({store.size(), t.wall, seq, u32(fields.size()), type});
    store.append(fields);
    if (state == up) transmit(kept.back(), false, t, out);
    return seq;
  }

  // ---------- receiving ----------

  // app gets every application message exactly once and in order, and says what it thinks of it.
  template <class App>
  void receive(const Msg& m, Time t, Outbox& out, App&& app) {
    heard_at = t.mono;
    probing = false;
    dead_at = NEVER;
    if (m[tag::BeginString] != "FIX.4.4") return quit("Incorrect BeginString", t, out);  // (2i)
    if (!m.seq) return quit("MsgSeqNum is missing", t, out);
    if (m[tag::SenderCompID] != peer || m[tag::TargetCompID] != me) {  // (2k)
      refuse(m, {9, 0, "CompID problem"}, t, out);
      return quit("CompID problem", t, out);
    }
    if (!on_time(m, t)) {  // (2o)
      refuse(m, {10, tag::SendingTime, "SendingTime accuracy problem"}, t, out);
      return quit("SendingTime accuracy problem", t, out);
    }
    bool dup = m.yes(tag::PossDupFlag);

    if (state == calling) {
      if (m.type != "A") return hang_up(out);  // (1B.e) they refused us, and the reason was in the text
      if (m.seq < next_in && !dup) return too_low(m, t, out);
      state = up;
      greet(m, t, out);
      for (auto k = kept_from(logon_seq); k != kept.end(); ++k) transmit(*k, false, t, out);  // what we wrote while we waited
      return;
    }

    if (m.type == "4" && !m.yes(tag::GapFillFlag)) return jump(m, t, out);
    if (m.seq > next_in && !bug(Bug::ignores_gap)) {
      if (m.type == "2" && !bug(Bug::wont_answer_early)) resend(m, t, out);  // (20) answer first, or both sides could wait for ever
      if (m.type == "5") return goodbye(t, out);
      if (bug(Bug::works_ahead) && !is_admin(m.type)) app(m);
      return ask(t, out);  // (2b)
    }
    if (m.seq < next_in) {
      if (bug(Bug::late_fill_rewinds) && m.type == "4") next_in = u32(m.num(tag::NewSeqNo));
      if (dup) return;  // (2e) seen before
      return too_low(m, t, out);
    }

    // Exactly the message we were waiting for.
    waiting = false;
    if (dup && bug(Bug::drops_resent) && m.type != "4") return;
    if (dup && m.type != "4") {
      i64 first = 0, now = 0;
      if (!read_time(m[tag::OrigSendingTime], first)) return refuse(m, {1, tag::OrigSendingTime, "Required tag missing"}, t, out);  // (2g)
      if (read_time(m[tag::SendingTime], now) && first > now) return refuse(m, {10, tag::OrigSendingTime, "SendingTime accuracy problem"}, t, out);  // (2f)
    }
    if (m.bad >= 0) return refuse(m, {m.bad, m.bad_tag, "Bad field"}, t, out);  // (14)
    next_in = m.seq + 1;
    if (m.type.size() == 1) switch (m.type[0]) {
        case '0': return;
        case '1':
          if (!m.has(tag::TestReqID)) return reject(m, {1, tag::TestReqID, "Required tag missing"}, t, out);
          if (m[tag::TestReqID].size() > 100) return reject(m, {5, tag::TestReqID, "TestReqID is longer than 100 characters"}, t, out);
          return admin("0", t, out, [&](Writer& w) { w.put(tag::TestReqID, m[tag::TestReqID]); });  // (4b)
        case '2': return resend(m, t, out);                                                         // (8)
        case '4': return gap_fill(m, t, out);
        case '5': return goodbye(t, out);
        case 'A': return reject(m, {99, 0, "Already logged on"}, t, out);
      }
    if (Verdict v = app(m); v.reason >= 0) reject(m, v, t, out);
  }

  // ---------- timers ----------

  void tick(Time t, Outbox& out) {
    if (state == down) return;
    if (t.mono >= silence_ends()) return hang_up(out);
    if (state != up) return;
    if (!probing && t.mono - heard_at >= beat * 6 / 5) probe(t, out);  // (6)
    if (t.mono - sent_at >= beat) admin("0", t, out, [](Writer&) {});  // (4a)
  }

  i64 deadline() const {  // when tick next has something to do
    if (state == down) return NEVER;
    if (state != up) return silence_ends();
    return std::min({silence_ends(), sent_at + beat, probing ? NEVER : heard_at + beat * 6 / 5});
  }

  // Everything that has to come back after a crash, as one number.
  u64 digest(u64 h) const {
    h = mix(mix(h, next_in), next_out);
    for (auto& k : kept) h = mix(mix(mix(h, k.seq), u64(k.type)), u64(k.wall));
    return mix(h, store);
  }
  void reserve(std::size_t messages) {
    prepare(kept, messages);
    prepare(store, messages * 200);
  }

 private:
  struct Kept {
    u64 at;  // where its fields begin in store
    i64 wall;
    u32 seq, size;
    char type;
  };
  std::vector<Kept> kept;
  std::string store;
  i64 sent_at = 0, heard_at = 0, since = 0, asked_at = 0, dead_at = NEVER;
  u32 logon_seq = 0;
  bool probing = false;  // we sent a TestRequest and have heard nothing since

  std::vector<Kept>::const_iterator kept_from(u64 seq) const {  // the first kept message with this number or a higher one
    return std::lower_bound(kept.begin(), kept.end(), seq, [](const Kept& a, u64 s) { return a.seq < s; });
  }

  void open(int c, State s, Time t) {
    hangup();
    conn = c;
    state = s;
    since = sent_at = heard_at = t.mono;
  }
  void hang_up(Outbox& out) {
    out.close(conn);
    hangup();
  }
  void quit(string_view why, Time t, Outbox& out) {  // something is seriously wrong: say so and hang up
    admin("5", t, out, [&](Writer& w) { w.put(tag::Text, why); });
    hang_up(out);
  }
  void too_low(const Msg& m, Time t, Outbox& out) {  // (2c)
    char text[80] = "MsgSeqNum too low, expecting ";
    char* p = put_uint(text + std::strlen(text), next_in);
    std::memcpy(p, " but received ", 14);
    p = put_uint(p + 14, m.seq);
    quit({text, std::size_t(p - text)}, t, out);
  }

  bool on_time(const Msg& m, Time t) const {
    i64 sent = 0;
    if (!read_time(m[tag::SendingTime], sent)) return false;
    if (!check_clock && !bug(Bug::client_checks_clock)) return true;
    i64 off = sent - t.wall;
    return off <= 120 * SEC && off >= -120 * SEC;
  }

  i64 silence_ends() const {  // when we give up on this connection
    if (state == calling || state == leaving || state == left) return since + 10 * SEC;
    return bug(Bug::never_hangs_up) ? NEVER : std::min(dead_at, heard_at + beat * 12 / 5);
  }

  template <class Fill>
  void admin(const char* type, Time t, Outbox& out, Fill&& fill) {  // never sent again, so it isn't kept
    Writer w;
    w.start(type, next_out++, me, peer, t.wall);
    fill(w);
    out.send(conn, w.finish());
    sent_at = t.mono;
  }
  void logon(Time t, Outbox& out) {
    admin("A", t, out, [&](Writer& w) {
      w.put(tag::EncryptMethod, '0').put(tag::HeartBtInt, beat / SEC);
      if (state == calling && !password.empty()) w.put(tag::Password, password);
    });
  }
  void greet(const Msg& m, Time t, Outbox& out) {  // both sides are logged on. Did we miss anything while we were away?
    if (bug(Bug::logon_hides_gap) && m.seq > next_in) next_in = m.seq;
    if (m.seq > next_in) ask(t, out);
    else if (m.seq == next_in) ++next_in;
  }
  void probe(Time t, Outbox& out) {
    probing = true;
    admin("1", t, out, [&](Writer& w) { w.put(tag::TestReqID, next_out); });
  }

  // Asks for everything from next_in on. While the answer is on its way, more messages from beyond the gap can arrive,
  // and asking again for each of them would start a storm. So: ask again only if the answer had started to come and
  // then broke off, or if nothing came for five seconds.
  void ask(Time t, Outbox& out) {
    if (waiting && (t.mono - asked_at < 5 * SEC || bug(Bug::asks_only_once))) return;
    waiting = true;
    asked_at = t.mono;
    admin("2", t, out, [&](Writer& w) { w.put(tag::BeginSeqNo, next_in).put(tag::EndSeqNo, 0); });
  }

  void resend(const Msg& m, Time t, Outbox& out) {
    u64 from = 0, to = 0;
    if (!m.num(tag::BeginSeqNo, from) || !m.num(tag::EndSeqNo, to)) return;
    if (to == 0 && bug(Bug::zero_means_none)) return;
    if (to == 0 || to >= next_out) to = next_out - 1;  // 0 means "everything after"
    if (from == 0 || from > to) return;
    auto k = kept_from(from);
    for (u64 seq = from; seq <= to;) {
      if (k != kept.end() && k->seq == seq) {
        transmit(*k++, true, t, out);
        ++seq;
        continue;
      }
      // Heartbeats and the like aren't worth sending again. One message covers the whole run of them.
      u64 next = k != kept.end() && k->seq <= to ? k->seq : to + 1;
      if (bug(Bug::fills_too_far) && next <= to) ++next, ++k;
      Writer w;
      w.start("4", u32(seq), me, peer, t.wall).put(tag::PossDupFlag, 'Y').time(tag::OrigSendingTime, t.wall);
      out.send(conn, w.put(tag::GapFillFlag, 'Y').put(tag::NewSeqNo, next).finish());
      sent_at = t.mono;
      seq = next;
    }
  }

  void transmit(const Kept& k, bool again, Time t, Outbox& out) {
    Writer w;
    w.start({&k.type, 1}, k.seq, me, peer, t.wall);
    if (again && !bug(Bug::no_dup_flag)) {
      w.put(tag::PossDupFlag, 'Y');
      // If our clock was put back since then, the first time looks later than now, and the other side has to refuse
      // the message (2f). For a fill that would be a disaster, so never claim more than now. Found by the simulator.
      i64 first = bug(Bug::first_sent_tomorrow) ? k.wall : std::min(k.wall, t.wall);
      if (!bug(Bug::no_original_time)) w.time(tag::OrigSendingTime, first);
    }
    out.send(conn, w.body(string_view(store).substr(k.at, k.size)).finish());
    sent_at = t.mono;
  }

  // A Reject is the only session message that is kept. If it gets lost, the other side has to hear it again:
  // it's the only thing that tells them their order was refused.
  void reject(const Msg& m, Verdict v, Time t, Outbox& out) {
    Writer w;
    w.put(tag::RefSeqNum, m.seq);
    if (v.tag) w.put(tag::RefTagID, v.tag);
    w.put(tag::RefMsgType, m.type.substr(0, 8)).put(tag::SessionRejectReason, v.reason).put(tag::Text, v.text);
    if (bug(Bug::reject_is_forgotten)) return admin("3", t, out, [&](Writer& x) { x.body(w.fields()); });
    send('3', w.fields(), t, out);
  }
  // A reject that also uses up the number. If it isn't this message's turn, say nothing: it will be resent and
  // handled then, and the other side may already have given it up as refused. Found by the simulator.
  void refuse(const Msg& m, Verdict v, Time t, Outbox& out) {
    if (m.seq == next_in) ++next_in;
    else if (!bug(Bug::refuses_early)) return;
    reject(m, v, t, out);
  }

  void gap_fill(const Msg& m, Time t, Outbox& out) {  // (10)
    u64 to = m.num(tag::NewSeqNo);
    if (to <= m.seq || to > 0xffff'fffe) return reject(m, {5, tag::NewSeqNo, "NewSeqNo may not lower the sequence number"}, t, out);
    next_in = u32(to);
  }
  void jump(const Msg& m, Time t, Outbox& out) {  // (11) SequenceReset-Reset: someone decided to skip messages for good
    u64 to = m.num(tag::NewSeqNo);
    if (to < next_in || to > 0xffff'fffe) return reject(m, {5, tag::NewSeqNo, "NewSeqNo may not lower the sequence number"}, t, out);
    next_in = u32(to);
    waiting = false;
  }

  void goodbye(Time t, Outbox& out) {
    if (state == leaving) return hang_up(out);  // (13a) they answered our goodbye
    if (state == left) return;
    admin("5", t, out, [](Writer&) {});  // (13b)
    state = left;
    since = t.mono;
  }
};

}  // namespace bf
