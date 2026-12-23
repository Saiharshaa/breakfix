// The exchange: one session per client and one order book per share.
#pragma once
#include <memory>

#include "book.hpp"
#include "node.hpp"

namespace bf {

inline constexpr string_view SHARES[] = {"NOVA", "ORCA", "PINE"};
inline constexpr int SHARE_COUNT = int(std::size(SHARES));

struct Member {
  std::string name, password;
};

struct Trade {
  u32 maker, taker, qty;
  i64 px;
  bool operator==(const Trade&) const = default;
};

// For checking against a second, much simpler matching engine: every order and cancel in the order they were handled.
struct Tape {
  struct Op {
    u32 order;
    bool cancel;
  };
  std::vector<Op> ops;
  std::vector<Trade> trades;
};

class Exchange {
 public:
  std::vector<Session> sessions;
  std::vector<Order> orders{1};  // an order's number is its place in this list
  u64 trades = 0, reports = 0, duplicates = 0;
  Tape* tape = nullptr;

  Exchange(const std::string& name, const std::vector<Member>& members) : books(new Book[SHARE_COUNT]) {
    for (auto& m : members) {
      Session s;
      s.me = name;
      s.peer = m.name;
      s.password = m.password;
      sessions.push_back(std::move(s));
    }
  }

  void apply(const Event& e, Outbox& out) {
    switch (e.kind) {
      case Event::start:  // after a crash or a clean stop, every old connection is gone
        for (auto& s : sessions) s.hangup();
        conns.clear();
        break;
      case Event::connect: conns.push_back({e.conn, -1, e.t.mono, {}}); break;
      case Event::disconnect:
        if (Conn* c = find(e.conn)) {
          if (c->who >= 0) sessions[std::size_t(c->who)].hangup();
          drop(c);
        }
        break;
      case Event::bytes:
        if (Conn* c = find(e.conn)) {
          bool open = true;
          c->in.feed(e.data, [&](const Msg& m) { return open = c->who < 0 ? hello(*c, m, e.t, out) : talk(*c, m, e.t, out); });
          if (!open) drop(c);
        }
        break;
      case Event::tick:
        for (auto& s : sessions) s.tick(e.t, out);
        std::erase_if(conns, [&](const Conn& c) {
          if (c.who >= 0) return sessions[std::size_t(c.who)].conn != c.id;
          if (e.t.mono < c.since + HELLO) return false;
          out.close(c.id);  // connected, but never said who they are
          return true;
        });
        break;
      case Event::command:  // the only one there is: close for the day
        for (auto& s : sessions) s.logout("The exchange is closing", e.t, out);
        break;
    }
  }

  i64 deadline() const {
    i64 d = NEVER;
    for (auto& s : sessions) d = std::min(d, s.deadline());
    for (auto& c : conns)
      if (c.who < 0) d = std::min(d, c.since + HELLO);
    return d;
  }

  const Order* find_order(int who, string_view clid) const {
    u32 n = lookup(who, clid);
    return n ? &orders[n] : nullptr;
  }
  const Book& book(int sym) const { return books[std::size_t(sym)]; }

  u64 digest() const {
    u64 h = mix(mix(trades, reports), duplicates);
    for (auto& s : sessions) h = s.digest(h);
    for (auto& o : orders) {
      h = mix(mix(mix(mix(h, o.qty), o.cum), o.left), u64(o.px));
      h = mix(mix(mix(h, u64(o.paid)), u64(o.status)), u64(o.next) << 32 | o.prev);
      h = mix(h, o.clid());
    }
    return h;
  }

  void reserve(std::size_t n) {  // for n orders, so that nothing has to be allocated while the market is open
    prepare(orders, n + 1);
    while (slots.size() < 2 * n + 2) slots.resize(slots.size() * 2);
    for (auto& s : sessions) s.reserve(2 * n);
  }

 private:
  static constexpr i64 HELLO = 10 * SEC;
  struct Conn {
    int id, who;  // who: the client's session, or -1 until they have logged on
    i64 since;
    Stream in;
  };
  std::vector<Conn> conns;
  std::unique_ptr<Book[]> books;
  std::vector<u32> slots = std::vector<u32>(64);  // (client, ClOrdID) -> order number. A plain open-addressing hash table

  Conn* find(int id) {
    for (auto& c : conns)
      if (c.id == id) return &c;
    return nullptr;
  }
  void drop(Conn* c) { conns.erase(conns.begin() + (c - conns.data())); }

  // ---------- who is this? (1S) ----------

  bool hello(Conn& c, const Msg& m, Time t, Outbox& out) {
    int who = -1;
    if (m.type == "A")
      for (std::size_t i = 0; i < sessions.size(); ++i)
        if (m[tag::SenderCompID] == sessions[i].peer && m[tag::TargetCompID] == sessions[i].me &&
            m[tag::Password] == sessions[i].password)
          who = int(i);
    if (who < 0) return out.close(c.id), false;  // (1S.c, 1S.e) a stranger gets no answer at all
    Session& s = sessions[std::size_t(who)];
    if (s.conn >= 0) {  // (1S.b) already here, or so we think
      s.doubt(t, out);
      out.close(c.id);
      return false;
    }
    c.who = who;
    s.accept(c.id, m, t, out);
    return s.conn == c.id;
  }

  bool talk(Conn& c, const Msg& m, Time t, Outbox& out) {
    Session& s = sessions[std::size_t(c.who)];
    s.receive(m, t, out, [&](const Msg& x) { return on_message(c.who, x, t, out); });
    return s.conn == c.id;
  }

  // ---------- orders ----------

  Verdict on_message(int who, const Msg& m, Time t, Outbox& out) {
    if (m.type == "D") return new_order(who, m, t, out);
    if (m.type == "F") return cancel(who, m, t, out);
    if (m.type == "3" || m.type == "j") return {};  // they didn't like something we sent. Arguing back could go on for ever
    bool known = m.type.size() == 1 ? (m.type[0] >= '0' && m.type[0] <= '9') || (m.type[0] >= 'A' && m.type[0] <= 'Z') || (m.type[0] >= 'a' && m.type[0] <= 'z')
                                    : m.type.size() == 2 && ((m.type[0] == 'A' && m.type[1] >= 'A' && m.type[1] <= 'Z') || (m.type[0] == 'B' && m.type[1] >= 'A' && m.type[1] <= 'H'));
    if (!known) return {11, tag::MsgType, "Invalid MsgType"};           // (2q)
    return business_reject(who, m, 3, "Unsupported message type", t, out);  // (2r)
  }

  Verdict business_reject(int who, const Msg& m, int why, const char* text, Time t, Outbox& out) {
    Writer w;
    w.put(tag::RefSeqNum, m.seq).put(tag::RefMsgType, m.type).put(tag::BusinessRejectReason, why).put(tag::Text, text);
    sessions[std::size_t(who)].send('j', w.fields(), t, out);
    return {};
  }

  Verdict new_order(int who, const Msg& m, Time t, Outbox& out) {
    for (int need : {tag::ClOrdID, tag::Symbol, tag::Side, tag::OrderQty, tag::OrdType, tag::TransactTime})
      if (!m.has(need)) return {1, need, "Required tag missing"};  // (14b)
    string_view id = m[tag::ClOrdID], symbol = m[tag::Symbol], side = m[tag::Side], type = m[tag::OrdType], tif = m[tag::TimeInForce];
    u64 qty = 0;
    i64 px = 0;
    if (id.size() > Order::ID) return {5, tag::ClOrdID, "ClOrdID is longer than 20 characters"};
    if (symbol.size() > Order::ID) return {5, tag::Symbol, "Symbol is longer than 20 characters"};
    if (side != "1" && side != "2") return {5, tag::Side, "Side must be 1 or 2"};  // (14e)
    if (type != "1" && type != "2") return {5, tag::OrdType, "OrdType must be 1 or 2"};
    if (!tif.empty() && tif != "0" && tif != "3") return {5, tag::TimeInForce, "TimeInForce must be 0 or 3"};
    if (!m.num(tag::OrderQty, qty)) return {6, tag::OrderQty, "Incorrect data format"};  // (14f)
    if (type == "2" && !m.has(tag::Price)) return business_reject(who, m, 5, "A limit order needs a price", t, out);  // (14m)
    if (type == "2" && !read_price(m[tag::Price], px)) return {6, tag::Price, "Incorrect data format"};

    Order o;
    o.owner = who;
    o.side = side == "1" ? BUY : SELL;
    o.px = px;
    o.now_or_never = type == "1" || tif == "3";
    o.id_size = u8(id.size());
    std::memcpy(o.client_id, id.data(), id.size());
    o.sym = u8(std::find(std::begin(SHARES), std::end(SHARES), symbol) - std::begin(SHARES));
    if (lookup(who, id)) {
      if (m.yes(tag::PossResend)) return {};  // (19) they weren't sure we had it. We do
      ++duplicates;
      o.status = '8';
      report(o, {.what = '8', .clid = id, .why = 6, .text = "Duplicate order", .symbol = symbol}, t, out);
      return {};
    }
    const char* problem = o.sym == SHARE_COUNT             ? "Unknown symbol"
                          : qty == 0 || qty > 1'000'000    ? "Quantity must be 1 to 1,000,000"
                          : type == "2" && !Book::valid(px) ? "Price must be 0.01 to 40.95, in cents"
                                                            : nullptr;
    o.id = u32(orders.size());
    o.qty = u32(qty > 1'000'000 ? 0 : qty);
    o.left = problem ? 0 : o.qty;
    o.status = problem ? '8' : '0';
    orders.push_back(o);
    remember(o.id);
    Order& mine = orders.back();
    report(mine, {.what = problem ? '8' : '0', .clid = id, .why = o.sym == SHARE_COUNT ? 1 : 99, .text = problem, .symbol = symbol}, t, out);
    if (problem) return {};

    if (tape) tape->ops.push_back({mine.id, false});
    Book& book = books[mine.sym];
    book.match(orders, mine, [&](Order& maker, u32 n, i64 at) {
      ++trades;
      if (tape) tape->trades.push_back({maker.id, mine.id, n, at});
      report(maker, {.what = 'F', .clid = maker.clid(), .qty = n, .px = at}, t, out);
      report(mine, {.what = 'F', .clid = mine.clid(), .qty = n, .px = at}, t, out);
    });
    if (!mine.left) return {};
    if (!mine.now_or_never) return book.add(orders, mine), Verdict{};
    mine.left = 0;  // whatever couldn't trade at once is cancelled
    mine.status = '4';
    report(mine, {.what = '4', .clid = mine.clid(), .text = "Nothing left to trade with"}, t, out);
    return {};
  }

  Verdict cancel(int who, const Msg& m, Time t, Outbox& out) {
    for (int need : {tag::OrigClOrdID, tag::ClOrdID, tag::Symbol, tag::Side, tag::TransactTime, tag::OrderQty})
      if (!m.has(need)) return {1, need, "Required tag missing"};
    for (int name : {tag::OrigClOrdID, tag::ClOrdID})
      if (m[name].size() > Order::ID) return {5, name, "An order's name has 20 characters at most"};
    u32 n = lookup(who, m[tag::OrigClOrdID]);
    if (!n || !orders[n].left) {  // never heard of it, or it finished first
      Writer w;
      (n ? w.put(tag::OrderID, n) : w.put(tag::OrderID, "NONE")).put(tag::ClOrdID, m[tag::ClOrdID]).put(tag::OrigClOrdID, m[tag::OrigClOrdID]);
      w.put(tag::OrdStatus, n ? orders[n].status : '8').put(tag::CxlRejResponseTo, '1').put(tag::CxlRejReason, n ? 0 : 1);
      sessions[std::size_t(who)].send('9', w.put(tag::Text, n ? "Too late to cancel" : "Unknown order").fields(), t, out);
      return {};
    }
    Order& o = orders[n];
    if (tape) tape->ops.push_back({n, true});
    books[o.sym].remove(orders, o);
    o.left = 0;
    o.status = '4';
    if (bug(Bug::cancel_forgets_fills)) o.cum = 0, o.paid = 0;
    report(o, {.what = '4', .clid = m[tag::ClOrdID], .original = o.clid()}, t, out);
    return {};
  }

  struct News {              // something that happened to an order
    char what;               // FIX ExecType. 0: accepted, F: traded, 4: cancelled, 8: refused
    string_view clid;        // the client's name for whatever we are answering: an order, or the cancelling of one
    string_view original{};  // after a cancel: the name of the order itself
    u32 qty = 0;             // traded just now
    i64 px = 0;
    int why = 0;             // FIX OrdRejReason
    const char* text = nullptr;
    string_view symbol{};    // what the client called the share, in case we don't know it
  };

  // Tells the client about it. Every report has its own ExecID.
  void report(const Order& o, const News& news, Time t, Outbox& out) {
    Writer w;
    o.id ? w.put(tag::OrderID, o.id) : w.put(tag::OrderID, "NONE");
    w.put(tag::ExecID, ++reports).put(tag::ExecType, news.what).put(tag::OrdStatus, o.status).put(tag::ClOrdID, news.clid);
    if (!news.original.empty()) w.put(tag::OrigClOrdID, news.original);
    w.put(tag::Symbol, o.sym < SHARE_COUNT ? SHARES[o.sym] : news.symbol).put(tag::Side, o.side == BUY ? '1' : '2').put(tag::OrderQty, o.qty);
    if (o.px) w.price(tag::Price, o.px);
    if (news.qty) w.put(tag::LastQty, news.qty).price(tag::LastPx, news.px);
    w.put(tag::LeavesQty, o.left).put(tag::CumQty, o.cum).price(tag::AvgPx, o.cum ? (o.paid + o.cum / 2) / o.cum : 0);
    w.time(tag::TransactTime, t.wall);
    if (news.what == '8') w.put(tag::OrdRejReason, news.why);
    if (news.text) w.put(tag::Text, news.text);
    sessions[std::size_t(o.owner)].send('8', w.fields(), t, out);
  }

  // ---------- finding an order by the client's own name for it ----------

  u32 lookup(int who, string_view clid) const {
    for (std::size_t i = mix(u64(who), clid);; ++i) {
      u32 n = slots[i & (slots.size() - 1)];
      if (!n || (orders[n].owner == who && orders[n].clid() == clid)) return n;
    }
  }
  void remember(u32 n) {
    if (orders.size() * 2 > slots.size()) {
      slots.assign(slots.size() * 2, 0);
      for (u32 i = 1; i < n; ++i) place(i);
    }
    place(n);
  }
  void place(u32 n) {
    std::size_t i = mix(u64(orders[n].owner), orders[n].clid());
    while (slots[i & (slots.size() - 1)]) ++i;
    slots[i & (slots.size() - 1)] = n;
  }
};

}  // namespace bf
