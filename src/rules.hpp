// The rules that must hold, whatever happens. They know nothing about how the engine works inside.
#pragma once
#include "exchange.hpp"
#include "trader.hpp"

namespace bf {

// The first field that FIX 4.4 requires in this kind of message but isn't there, or 0. The exchange has its own checks for
// what comes in. This is for what goes out.
inline int missing(const Msg& m) {
  auto first = [&](std::initializer_list<int> tags) {
    for (int t : tags)
      if (!m.has(t)) return t;
    return 0;
  };
  if (int t = first({tag::SenderCompID, tag::TargetCompID, tag::SendingTime})) return t;
  switch (m.type.size() == 1 ? m.type[0] : 0) {
    case '1': return first({tag::TestReqID});
    case '2': return first({tag::BeginSeqNo, tag::EndSeqNo});
    case '3': return first({tag::RefSeqNum});
    case '4': return first({tag::NewSeqNo});
    case '8': return first({tag::OrderID, tag::ExecID, tag::ExecType, tag::OrdStatus, tag::Symbol, tag::Side, tag::LeavesQty, tag::CumQty, tag::AvgPx});
    case '9': return first({tag::OrderID, tag::ClOrdID, tag::OrigClOrdID, tag::OrdStatus, tag::CxlRejResponseTo});
    case 'A': return first({tag::EncryptMethod, tag::HeartBtInt});
    case 'D': return first({tag::ClOrdID, tag::Symbol, tag::Side, tag::TransactTime, tag::OrderQty, tag::OrdType});
    case 'F': return first({tag::OrigClOrdID, tag::ClOrdID, tag::Symbol, tag::Side, tag::TransactTime, tag::OrderQty});
    case 'j': return first({tag::RefMsgType, tag::BusinessRejectReason});
    default: return 0;
  }
}

// Listens to one direction of one session, like a tap on the line. It only sees what was really sent.
class Police {
  std::vector<u64> said;  // what each sequence number stood for. 0: not used yet, 1: a session message, else a fingerprint
 public:
  // in_use: this is the connection that the client opened last. On an older one, a complaint about numbers is about a
  // message that was stuck in the network while the client gave up and logged on again somewhere else. That's the
  // network's doing, and nobody has forgotten anything (storm 3,955,925).
  const char* hear(const Msg& m, bool in_use) {
    if (m.bad >= 0) return "a message with a bad field was sent";
    if (missing(m)) return "a message was sent without a field that FIX requires";
    if (in_use && m.type == "5" && m[tag::Text].substr(0, 17) == "MsgSeqNum too low") return "two healthy sides disagreed about the numbers";
    if (m.type == "4") {
      for (u64 s = m.seq; s < m.num(tag::NewSeqNo) && s < said.size(); ++s)
        if (said[s] > 1) return "a gap fill skipped a real message";
      return nullptr;
    }
    u64 h = 1;
    if (!is_admin(m.type) || m.type == "3") {
      h = mix(7, m.type);
      for (int i = 3; i < m.n; ++i)
        if (!in_header(m.tags[i]) && m.tags[i] != tag::CheckSum) h = mix(mix(h, u64(m.tags[i])), m.vals[i]);
      h |= 2;
    }
    if (said.size() <= m.seq) said.resize(m.seq * 2 + 64);
    if (said[m.seq] && said[m.seq] != h) return "one sequence number was used for two different messages";
    said[m.seq] = h;
    return nullptr;
  }
};

// The matching engine again, as simply as it can be written: look at every order, every time.
inline std::vector<Trade> match_slowly(const std::vector<Order>& orders, const std::vector<Tape::Op>& ops) {
  struct Waiting {
    const Order* o;
    u32 left;
  };
  std::vector<Waiting> book;
  std::vector<Trade> trades;
  for (auto& op : ops) {
    if (op.cancel) {
      std::erase_if(book, [&](const Waiting& w) { return w.o->id == op.order; });
      continue;
    }
    const Order& me = orders[op.order];
    u32 left = me.qty;
    while (left) {
      Waiting* best = nullptr;
      for (auto& w : book) {
        if (w.o->sym != me.sym || w.o->side == me.side) continue;
        if (me.px && (me.side == BUY ? w.o->px > me.px : w.o->px < me.px)) continue;
        if (!best || (me.side == BUY ? w.o->px < best->o->px : w.o->px > best->o->px)) best = &w;  // ties: the first one stays
      }
      if (!best) break;
      u32 n = std::min(left, best->left);
      trades.push_back({best->o->id, me.id, n, best->o->px});
      left -= n;
      best->left -= n;
      std::erase_if(book, [](const Waiting& w) { return !w.left; });
    }
    if (left && !me.now_or_never) book.push_back({&me, left});
  }
  return trades;
}

struct Problem {
  std::string what, where;  // empty if everything is fine
};

// The end of the day: does everyone's own record say the same thing?
inline Problem compare(const Exchange& ex, const std::vector<const Trader*>& traders) {
  if (ex.duplicates) return {"an order reached the book twice", ""};
  for (const Trader* tr : traders) {
    const Session& a = tr->session;
    std::size_t who = 0;
    while (who < ex.sessions.size() && ex.sessions[who].peer != a.me) ++who;
    if (who == ex.sessions.size()) return {"the exchange doesn't know this client", a.me};
    const Session& b = ex.sessions[who];
    if (a.next_out != b.next_in || b.next_out != a.next_in)
      return {"the two sides don't agree on the next number", a.me + " to the exchange: " + std::to_string(a.next_out) + " and " + std::to_string(b.next_in) + ". Back: " +
                                                                  std::to_string(b.next_out) + " and " + std::to_string(a.next_in)};
    if (tr->breaks) return {"the client's running total didn't match the exchange's", a.me};
    u32 known = 0;
    for (std::size_t i = 0; i < tr->orders.size(); ++i) {
      auto& mine = tr->orders[i];
      const Order* theirs = ex.find_order(int(who), tr->name_of(i));
      std::string which = tr->name_of(i) + ", sent as message " + std::to_string(mine.seq);
      if (mine.status == 'R') {
        if (theirs) return {"an order was refused and accepted", which};
        continue;
      }
      if (mine.status == 'A') return {theirs ? "the client was never told about its order" : "an order was lost", which};
      if (!theirs) return {"an order was lost", which};
      ++known;
      if (mine.status != theirs->status || mine.cum != theirs->cum || mine.left != theirs->left || mine.paid != theirs->paid)
        return {"client and exchange disagree about an order",
                which + ": status " + mine.status + " and " + theirs->status + ", filled " + std::to_string(mine.cum) + " and " + std::to_string(theirs->cum)};
      if (mine.cancelling) return {"a cancel was never answered", which};
    }
    for (std::size_t i = 1; i < ex.orders.size(); ++i) known -= ex.orders[i].owner == int(who);
    if (known) return {"the exchange has an order that the client never sent", a.me};
  }

  i64 shares[2] = {0, 0}, money[2] = {0, 0};
  for (std::size_t i = 1; i < ex.orders.size(); ++i) {
    const Order& o = ex.orders[i];
    std::string which = "order " + std::to_string(i);
    if (o.cum + o.left > o.qty) return {"more was traded than ordered", which};
    if (o.status == '2' && o.cum != o.qty) return {"a filled order wasn't full", which};
    shares[o.side] += o.cum;
    money[o.side] += o.paid;
  }
  if (shares[BUY] != shares[SELL] || money[BUY] != money[SELL]) return {"what was bought isn't what was sold", ""};
  for (int s = 0; s < SHARE_COUNT; ++s)
    if (int bid = ex.book(s).best(BUY), ask = ex.book(s).best(SELL); bid >= 0 && ask >= 0 && bid >= ask)
      return {"the best buyer and seller should have traded", std::string(SHARES[s])};
  return {};
}

}  // namespace bf
