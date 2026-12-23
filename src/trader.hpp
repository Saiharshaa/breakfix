// A client of the exchange. It sends orders and keeps its own record of what became of each one,
// so that afterwards the two records can be compared.
#pragma once
#include "book.hpp"
#include "node.hpp"

namespace bf {

struct Command {  // what the person at the keyboard wants. It goes through the journal too
  enum : u8 { order, cancel, leave };
  u8 what = order, side = BUY, sym = 0, now_or_never = 0;
  u32 qty = 0, which = 0, unused = 0;
  i64 px = 0;  // 0 for a market order

  string_view bytes() const { return {reinterpret_cast<const char*>(this), sizeof *this}; }
};
static_assert(sizeof(Command) == 24);

class Trader {
 public:
  struct Mine {
    u32 seq, cancel_seq = 0;  // the numbers our messages went out under
    u32 qty, cum = 0, left;
    i64 px, paid = 0;
    u8 side, sym;
    bool cancelling = false;
    char status = 'A';  // A: sent, no answer yet. R: refused before it became an order. Otherwise the same as on the exchange
    bool working() const { return status == '0' || status == '1'; }
  };
  Session session;
  std::vector<Mine> orders;
  u64 breaks = 0;  // times the exchange's figures didn't match ours

  Trader(const std::string& name, const std::string& exchange, const std::string& password, i64 beat) {
    session.me = name;
    session.peer = exchange;
    session.password = password;
    session.beat = beat;
    // The official rule for a message with a wrong time is: reject it and move on. For an order that's fine, because the
    // client is told. For a fill it would mean the client never learns that it traded. So a client doesn't check.
    session.check_clock = false;
  }

  void apply(const Event& e, Outbox& out) {
    switch (e.kind) {
      case Event::start:
        session.hangup();
        in.rest.clear();
        break;
      case Event::connect:
        in.rest.clear();
        session.dial(e.conn, e.t, out);
        break;
      case Event::disconnect:
        if (e.conn == session.conn) session.hangup();
        break;
      case Event::bytes:
        if (e.conn != session.conn) break;
        in.feed(e.data, [&](const Msg& m) {
          session.receive(m, e.t, out, [&](const Msg& x) { return on_message(x); });
          return session.conn == e.conn;
        });
        break;
      case Event::tick: session.tick(e.t, out); break;
      case Event::command: {
        Command c;
        std::memcpy(&c, e.data.data(), sizeof c);
        if (c.what == Command::order) place(c, e.t, out);
        if (c.what == Command::cancel) cancel(c.which, e.t, out);
        if (c.what == Command::leave) session.logout("", e.t, out);
      }
    }
  }

  i64 deadline() const { return session.deadline(); }

  std::string name_of(std::size_t n) const { return session.me + "-" + std::to_string(n); }

  u64 digest() const {
    u64 h = session.digest(breaks);
    for (auto& o : orders) {
      h = mix(mix(mix(mix(h, o.seq), o.cancel_seq), o.cum), o.left);
      h = mix(mix(mix(h, u64(o.paid)), u64(o.status)), o.cancelling);
    }
    return h;
  }

 private:
  Stream in;

  void place(const Command& c, Time t, Outbox& out) {
    Mine o{.seq = 0, .qty = c.qty, .left = c.qty, .px = c.px, .side = c.side, .sym = c.sym};
    Writer w;
    w.put(tag::ClOrdID, name_of(orders.size())).put(tag::Symbol, c.sym < 3 ? string_view("NOVAORCAPINE").substr(c.sym * 4u, 4) : "XXXX");
    w.put(tag::Side, c.side == BUY ? '1' : '2').time(tag::TransactTime, t.wall).put(tag::OrderQty, c.qty).put(tag::OrdType, c.px ? '2' : '1');
    if (c.px) w.price(tag::Price, c.px);
    if (c.now_or_never) w.put(tag::TimeInForce, '3');
    o.seq = session.send('D', w.fields(), t, out);
    orders.push_back(o);
  }

  void cancel(u32 n, Time t, Outbox& out) {
    if (n >= orders.size() || !orders[n].working() || orders[n].cancelling) return;
    Mine& o = orders[n];
    Writer w;
    w.put(tag::OrigClOrdID, name_of(n)).put(tag::ClOrdID, name_of(n) + "x").put(tag::Symbol, string_view("NOVAORCAPINE").substr(o.sym * 4u, 4));
    w.put(tag::Side, o.side == BUY ? '1' : '2').time(tag::TransactTime, t.wall).put(tag::OrderQty, o.qty);
    o.cancel_seq = session.send('F', w.fields(), t, out);
    o.cancelling = true;
  }

  Mine* find(string_view clid) {
    u64 n = 0;
    string_view me = session.me;
    if (clid.size() <= me.size() || clid.substr(0, me.size()) != me || clid[me.size()] != '-') return nullptr;
    return read_uint(clid.substr(me.size() + 1), n) && n < orders.size() ? &orders[n] : nullptr;
  }

  Verdict on_message(const Msg& m) {
    if (m.type == "8") {
      Mine* o = find(m[m.has(tag::OrigClOrdID) ? tag::OrigClOrdID : tag::ClOrdID]);
      if (!o) return ++breaks, Verdict{};
      if (m[tag::ExecType] == "F") {
        u32 n = u32(m.num(tag::LastQty));
        o->cum += n;
        o->left -= n;
        o->paid += i64(u64(m.price(tag::LastPx)) * n);
      }
      o->status = m[tag::OrdStatus].empty() ? '?' : m[tag::OrdStatus][0];
      if (o->status == '4' || o->status == '8') o->left = 0;
      if (o->status == '4' || o->status == '2') o->cancelling = o->cancelling && o->status == '2';  // a cancel that lost the race still gets its answer
      if (o->cum != m.num(tag::CumQty) || o->left != m.num(tag::LeavesQty)) ++breaks;
    } else if (m.type == "9") {
      if (Mine* o = find(m[tag::OrigClOrdID])) o->cancelling = false;
      else ++breaks;
    } else if (m.type == "3" || m.type == "j") {  // the exchange refused one of our messages: which one?
      u64 seq = m.num(tag::RefSeqNum);
      for (auto& o : orders) {
        if (o.seq == seq) o.status = 'R', o.left = 0;
        if (o.cancel_seq == seq) o.cancelling = false;
      }
    } else {
      return {11, tag::MsgType, "Invalid MsgType"};
    }
    return {};
  }
};

}  // namespace bf
