// The order book for one share: best price first, and at the same price, first come first served.
#pragma once
#include <algorithm>
#include <bit>
#include <vector>

#include "bugs.hpp"
#include "fix.hpp"

namespace bf {

inline constexpr u8 BUY = 0, SELL = 1;

struct Order {
  static constexpr std::size_t ID = 20;
  u32 id = 0, qty = 0, cum = 0, left = 0;  // cum: traded so far. left: still wanted
  i64 px = 0;                              // 0 means a market order: any price
  i64 paid = 0;                            // price times shares, added up
  u32 prev = 0, next = 0;                  // neighbours in the queue at this price. Order 0 doesn't exist
  int owner = 0;
  u8 sym = 0, side = BUY, id_size = 0;
  bool now_or_never = false;
  char status = '0';                       // FIX OrdStatus: 0 working, 1 partly filled, 2 filled, 4 cancelled, 8 rejected
  char client_id[ID] = {};

  string_view clid() const { return {client_id, id_size}; }
};

// Every price has its own slot, and one bit says whether anyone is waiting there.
// The best price is then two bit scans away, however many orders there are.
class Book {
 public:
  static constexpr int LEVELS = 4096;       // 0.01 to 40.95. Like a real exchange's price limits, only narrower
  static constexpr i64 TICK = PX / 100;     // one cent
  static bool valid(i64 px) { return px >= TICK && px < LEVELS * TICK && px % TICK == 0; }

  int best(int side) const {  // -1 if nobody is there
    if (!top[side]) return -1;
    bool high = side == BUY || bug(Bug::wrong_best_price);
    int w = high ? 63 - std::countl_zero(top[side]) : std::countr_zero(top[side]);
    return w * 64 + (high ? 63 - std::countl_zero(bits[side][w]) : std::countr_zero(bits[side][w]));
  }

  // Trades until the new order is done or the prices no longer meet. The one who waited gets their price.
  template <class OnTrade>
  void match(std::vector<Order>& all, Order& taker, OnTrade&& on_trade) {
    while (taker.left) {
      int lv = best(!taker.side);
      if (lv < 0) return;
      i64 px = lv * TICK;
      if (taker.px && (taker.side == BUY ? px > taker.px : px < taker.px)) return;
      Order& maker = all[queues[!taker.side][lv].head];
      u32 n = std::min(taker.left, maker.left);
      bool partly = n < maker.left;
      for (Order* o : {&maker, &taker}) {
        o->cum += n;
        o->paid += px * n;
        o->left -= n;
        o->status = o->left ? '1' : '2';
      }
      if (partly && bug(Bug::maker_keeps_size)) maker.left += n;
      if (!maker.left) remove(all, maker);
      on_trade(maker, n, px);
    }
  }

  void add(std::vector<Order>& all, Order& o) {
    int lv = int(o.px / TICK);
    Queue& q = queues[o.side][lv];
    if (bug(Bug::newest_first) && q.head) {
      o.next = q.head;
      all[q.head].prev = o.id;
      q.head = o.id;
      return;
    }
    o.prev = q.tail;
    o.next = 0;
    if (q.tail) all[q.tail].next = o.id;
    else q.head = o.id;
    q.tail = o.id;
    bits[o.side][lv / 64] |= 1ull << (lv % 64);
    top[o.side] |= 1ull << (lv / 64);
  }

  void remove(std::vector<Order>& all, Order& o) {
    int lv = int(o.px / TICK);
    Queue& q = queues[o.side][lv];
    (o.prev ? all[o.prev].next : q.head) = o.next;
    (o.next ? all[o.next].prev : q.tail) = o.prev;
    o.prev = o.next = 0;
    if (q.head) return;
    bits[o.side][lv / 64] &= ~(1ull << (lv % 64));
    if (!bits[o.side][lv / 64]) top[o.side] &= ~(1ull << (lv / 64));
  }

 private:
  struct Queue {
    u32 head = 0, tail = 0;
  };
  Queue queues[2][LEVELS];
  u64 bits[2][LEVELS / 64] = {};
  u64 top[2] = {};
};

}  // namespace bf
