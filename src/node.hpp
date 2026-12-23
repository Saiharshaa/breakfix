// What the exchange and the clients have in common.
// Each is a pure function of its journal: the same events, in the same order, give the same state and the same messages.
// That is what makes a crash survivable. Write down what happened, then react to it, and after a crash read it all again.
#pragma once
#include <bit>
#include <string>

#include "session.hpp"

namespace bf {

static_assert(std::endian::native == std::endian::little, "the journal is written in little-endian order");

struct Event {
  enum Kind : u8 { start, connect, bytes, disconnect, tick, command };
  Kind kind = tick;
  int conn = -1;
  Time t;
  string_view data;
};

namespace journal {

struct Head {
  u64 sum;  // covers everything behind it
  i64 mono, wall;
  u64 safe;  // how much of the file was certainly on disk when this was written
  u32 size;
  int conn;
  u32 kind, zero;
};
static_assert(sizeof(Head) == 48);

inline void add(std::string& out, const Event& e, std::size_t safe) {
  Head h{0, e.t.mono, e.t.wall, safe, u32(e.data.size()), e.conn, e.kind, 0};
  std::size_t at = out.size();
  out.append(reinterpret_cast<const char*>(&h), sizeof h).append(e.data);
  h.sum = mix(0, string_view(out).substr(at + 8));
  std::memcpy(out.data() + at, &h.sum, 8);
}

inline bool read(string_view file, std::size_t at, Head& h) {  // is there a whole, undamaged record here?
  if (file.size() - at < sizeof h) return false;
  std::memcpy(&h, file.data() + at, sizeof h);
  return h.kind <= Event::command && !h.zero && h.size <= file.size() - at - sizeof h && h.sum == mix(0, file.substr(at + 8, sizeof h - 8 + h.size));
}

struct End {
  std::size_t at;  // where the good records stop
  bool damaged;    // something that was safely on disk can't be read any more
};

// Calls on_event for every record, up to the first bad one. A bad record can mean two very different things:
//   - A crash cut off the last write. Nothing in it was ever answered, so it's safe to forget.
//   - The disk has lost something it had already stored. Forgetting that would mean breaking promises, so don't start.
// If a later record says "everything up to here was safe" about the bad one, it's the second.
template <class F>
End replay(string_view file, F&& on_event) {
  std::size_t at = 0;
  Head h;
  for (; read(file, at, h); at += sizeof h + h.size)
    on_event(Event{Event::Kind(h.kind), h.conn, {h.mono, h.wall}, file.substr(at + sizeof h, h.size)});
  for (std::size_t later = at + 1; later < file.size(); ++later)
    if (read(file, later, h) && h.safe > at) return {at, true};
  return {at, false};
}

}  // namespace journal

// Turns the bytes of one connection into messages. A read can end anywhere, even in the middle of a number.
struct Stream {
  std::string rest;
  u64 garbled = 0;

  template <class F>
  void feed(string_view in, F&& on_message) {  // on_message returns false once the connection is closed
    if (!rest.empty()) in = rest.append(in);
    std::size_t at = 0;
    while (at < in.size()) {
      Cut c = next_frame(in.substr(at));
      if (c.what == Frame::more) break;
      Msg m;
      if (c.what == Frame::garbled || !parse(in.substr(at, c.size), m)) ++garbled;  // (2d) skip it. The gap will be noticed
      else if (!on_message(m)) return rest.clear();
      at += c.size;
    }
    if (rest.empty()) rest.assign(in.substr(at));
    else rest.erase(0, at);
  }
};

}  // namespace bf
