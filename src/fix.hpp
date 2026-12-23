// FIX messages on the wire: cut them out of a byte stream, read them, write them.
// Nothing here allocates memory, throws, or asks what time it is.
#pragma once
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace bf {

using std::string_view;
using i64 = std::int64_t;
using u64 = std::uint64_t;
using u32 = std::uint32_t;
using u8 = std::uint8_t;

inline constexpr char SOH = '\x01';           // the byte that ends every field
inline constexpr std::size_t MAX_MSG = 1024;  // longest message we send or accept
inline constexpr i64 MS = 1'000'000;          // all times are nanoseconds
inline constexpr i64 SEC = 1000 * MS;
inline constexpr i64 PX = 10'000;             // prices are whole numbers of 1/10,000

// mono only moves forward, so timers use it. wall is the clock on the wall, so timestamps use it.
struct Time {
  i64 mono = 0, wall = 0;
};

namespace tag {
enum : int {
  AvgPx = 6, BeginSeqNo = 7, BeginString = 8, BodyLength = 9, CheckSum = 10, ClOrdID = 11, CumQty = 14,
  EndSeqNo = 16, ExecID = 17, LastPx = 31, LastQty = 32, MsgSeqNum = 34, MsgType = 35, NewSeqNo = 36,
  OrderID = 37, OrderQty = 38, OrdStatus = 39, OrdType = 40, OrigClOrdID = 41, PossDupFlag = 43, Price = 44,
  RefSeqNum = 45, SenderCompID = 49, SendingTime = 52, Side = 54, Symbol = 55, TargetCompID = 56, Text = 58,
  TimeInForce = 59, TransactTime = 60, PossResend = 97, EncryptMethod = 98, CxlRejReason = 102,
  OrdRejReason = 103, HeartBtInt = 108, TestReqID = 112, OrigSendingTime = 122, GapFillFlag = 123,
  ResetSeqNumFlag = 141, ExecType = 150, LeavesQty = 151, RefTagID = 371, RefMsgType = 372,
  SessionRejectReason = 373, BusinessRejectReason = 380, CxlRejResponseTo = 434, Password = 554
};
}

// ---------- numbers ----------

inline bool read_uint(string_view s, u64& out) {  // digits only: no sign, no spaces, no overflow
  if (s.empty() || s.size() > 18) return false;
  u64 v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + u64(c - '0');
  }
  out = v;
  return true;
}

inline bool read_price(string_view s, i64& out) {  // "10.02" -> 100200. A fifth decimal is refused, not rounded
  auto dot = s.find('.');
  string_view a = s.substr(0, dot), b = dot == string_view::npos ? string_view{} : s.substr(dot + 1);
  u64 whole = 0, part = 0;
  if (a.size() > 12 || b.size() > 4 || !read_uint(a, whole) || (!b.empty() && !read_uint(b, part))) return false;
  for (std::size_t i = b.size(); i < 4; ++i) part *= 10;
  out = i64(whole) * PX + i64(part);
  return true;
}

inline char* put_uint(char* p, u64 v) {  // returns the new end
  if (v < 1000) {                         // nearly all of them: tags, sides, small quantities
    if (v >= 100) *p++ = char('0' + v / 100);
    if (v >= 10) *p++ = char('0' + v / 10 % 10);
    *p++ = char('0' + v % 10);
    return p;
  }
  char t[20];
  int n = 0;
  do t[n++] = char('0' + v % 10);
  while (v /= 10);
  while (n) *p++ = t[--n];
  return p;
}

inline char* put_digits(char* p, u64 v, int width) {
  for (int i = width; i--; v /= 10) p[i] = char('0' + v % 10);
  return p + width;
}

// ---------- time, written as 20261223-17:05:09.123 ----------

inline constexpr std::size_t STAMP = 21;

inline char* put_time(char* p, i64 wall) {
  i64 ms = wall / MS, days = ms / 86'400'000, rest = ms % 86'400'000;
  // Days since 1970 to year, month and day: Howard Hinnant's civil_from_days.
  i64 z = days + 719'468, era = z / 146'097;
  u64 doe = u64(z - era * 146'097), yoe = (doe - doe / 1460 + doe / 36'524 - doe / 146'096) / 365;
  u64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
  u64 d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + u64(era) * 400 + (m <= 2);
  p = put_digits(put_digits(put_digits(p, y, 4), m, 2), d, 2);
  *p++ = '-';
  p = put_digits(p, u64(rest / 3'600'000), 2);
  *p++ = ':';
  p = put_digits(p, u64(rest / 60'000 % 60), 2);
  *p++ = ':';
  p = put_digits(p, u64(rest / 1000 % 60), 2);
  *p++ = '.';
  return put_digits(p, u64(rest % 1000), 3);
}

inline bool read_time(string_view s, i64& out) {  // with or without milliseconds
  bool ms3 = s.size() == STAMP;
  if ((!ms3 && s.size() != 17) || s[8] != '-' || s[11] != ':' || s[14] != ':' || (ms3 && s[17] != '.')) return false;
  u64 y, m, d, hh, mm, ss, ms = 0;
  if (!read_uint(s.substr(0, 4), y) || !read_uint(s.substr(4, 2), m) || !read_uint(s.substr(6, 2), d)) return false;
  if (!read_uint(s.substr(9, 2), hh) || !read_uint(s.substr(12, 2), mm) || !read_uint(s.substr(15, 2), ss)) return false;
  if (ms3 && !read_uint(s.substr(18, 3), ms)) return false;
  if (y < 1970 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31 || hh > 23 || mm > 59 || ss > 60) return false;
  y -= m <= 2;
  u64 era = y / 400, yoe = y - era * 400, doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  i64 days = i64(era * 146'097 + yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719'468;
  out = ((days * 86'400 + i64(hh * 3600 + mm * 60 + ss)) * 1000 + i64(ms)) * MS;
  return true;
}

// ---------- finding messages in a stream ----------

inline u8 checksum(string_view s) {
  u32 n = 0;
  for (char c : s) n += u8(c);
  return u8(n);
}

enum class Frame { more, ok, garbled };  // more: the rest of the message hasn't arrived yet

struct Cut {
  Frame what;
  std::size_t size;  // how many bytes to take off the front
};

// A garbled message is skipped only up to the next "8=FIX". The one behind it may be fine.
inline Cut next_frame(string_view in) {
  constexpr string_view start = "8=FIX";
  auto garbled = [&] {
    auto next = in.find(start, 1);
    if (next != string_view::npos) return Cut{Frame::garbled, next};
    return Cut{Frame::garbled, in.size() > start.size() ? in.size() - start.size() + 1 : 1};
  };
  auto have = in.size() < start.size() ? in.size() : start.size();
  if (in.substr(0, have) != start.substr(0, have)) return garbled();
  auto end = in.substr(0, 16).find(SOH);
  if (end == string_view::npos) return in.size() < 16 ? Cut{Frame::more, 0} : garbled();

  string_view rest = in.substr(end + 1);  // "9=123|35=D|..."
  if (rest.size() < 2) return rest.empty() || rest[0] == '9' ? Cut{Frame::more, 0} : garbled();
  if (rest[0] != '9' || rest[1] != '=') return garbled();
  auto stop = rest.substr(0, 8).find(SOH);
  if (stop == string_view::npos) return rest.size() < 8 ? Cut{Frame::more, 0} : garbled();
  u64 body = 0, sum = 0;
  if (!read_uint(rest.substr(2, stop - 2), body)) return garbled();

  std::size_t tail = end + 1 + stop + 1 + body, size = tail + 7;  // tail: where "10=nnn|" has to be
  if (size > MAX_MSG) return garbled();
  if (in.size() < size) return {Frame::more, 0};
  if (in.substr(tail, 3) != "10=" || in[size - 1] != SOH || !read_uint(in.substr(tail + 3, 3), sum)) return garbled();
  if (sum != checksum(in.substr(0, tail))) return garbled();
  return {Frame::ok, size};
}

// ---------- reading ----------

struct Msg {
  static constexpr int MAX = 48;
  string_view raw, type;
  u32 seq = 0;                 // MsgSeqNum, or 0 if it's missing
  int bad = -1, bad_tag = 0;   // a SessionRejectReason and the field it's about, or -1 if the fields are fine
  int n = 0;
  int tags[MAX];
  string_view vals[MAX];
  u8 at[512];                  // tag -> position + 1, so a lookup doesn't have to search

  string_view operator[](int t) const {
    if (t < 512) return at[t] ? vals[at[t] - 1] : string_view{};
    for (int i = 0; i < n; ++i)
      if (tags[i] == t) return vals[i];
    return {};
  }
  bool has(int t) const { return !(*this)[t].empty(); }
  bool yes(int t) const { return (*this)[t] == "Y"; }
  bool num(int t, u64& v) const { return read_uint((*this)[t], v); }
  u64 num(int t) const {
    u64 v = 0;
    read_uint((*this)[t], v);
    return v;
  }
  i64 price(int t) const {
    i64 v = 0;
    read_price((*this)[t], v);
    return v;
  }
};

// Logon, heartbeats and so on: messages about the session itself, not about orders.
inline bool is_admin(string_view type) { return type.size() == 1 && ((type[0] >= '0' && type[0] <= '5') || type[0] == 'A'); }

inline bool in_header(int t) {
  switch (t) {
    case tag::BeginString: case tag::BodyLength: case tag::MsgType: case tag::MsgSeqNum: case tag::SenderCompID:
    case tag::TargetCompID: case tag::SendingTime: case tag::PossDupFlag: case tag::PossResend: case tag::OrigSendingTime:
    case 50: case 57: case 90: case 91: case 115: case 116: case 128: case 129: case 142: case 143: case 144: case 145:
    case 212: case 213: case 347: case 369: return true;
    default: return false;
  }
}

// raw has already passed next_frame. False means it can't be read as FIX at all, which counts as garbled.
inline bool parse(string_view raw, Msg& m) {
  m.raw = raw;
  m.type = {};
  m.seq = 0;
  m.n = m.bad_tag = 0;
  m.bad = -1;
  std::memset(m.at, 0, sizeof m.at);
  auto complain = [&](int why, int t) {
    if (m.bad < 0) m.bad = why, m.bad_tag = t;
  };
  bool body = false;
  const char *p = raw.data(), *end = p + raw.size();
  while (p < end) {
    int t = 0;
    const char* q = p;
    while (q < end && *q >= '0' && *q <= '9' && q - p < 7) t = t * 10 + (*q++ - '0');
    if (q == p || q == end || *q != '=') return false;
    const char* v = ++q;
    q = static_cast<const char*>(std::memchr(v, SOH, std::size_t(end - v)));
    if (!q || m.n == Msg::MAX) return false;
    if (t == 0 || (t > 956 && t < 5000) || t > 9999) complain(0, t);  // FIX 4.4 ends at 956; 5000-9999 are private
    if (q == v) complain(4, t);
    if (!m[t].empty()) complain(13, t);
    if (!in_header(t)) body = true;
    else if (body) complain(14, t);
    m.tags[m.n] = t;
    m.vals[m.n++] = {v, std::size_t(q - v)};
    if (t < 512 && !m.at[t]) m.at[t] = u8(m.n);
    p = q + 1;
  }
  if (m.n < 4 || m.tags[2] != tag::MsgType) return false;
  m.type = m.vals[2];
  if (u64 s = 0; m.num(tag::MsgSeqNum, s) && s < 0xffff'ffff) m.seq = u32(s);
  return true;
}

// ---------- writing ----------

// Builds one message: the body first, then the header in front of it, because the header holds the body's length.
class Writer {
  static constexpr std::size_t HEAD = 24;
  char buf[MAX_MSG];
  char* p = buf + HEAD;
  bool full = false;

  bool room(std::size_t n) {
    if (p + n + 16 > buf + sizeof buf) full = true;
    return !full;
  }
  void name(int t) {
    p = put_uint(p, u64(t));
    *p++ = '=';
  }

 public:
  Writer() {}  // leaves buf as it is: clearing 1 KB for every message would be wasted time
  Writer(const Writer&) = delete;

  Writer& start(string_view type, u32 seq, string_view from, string_view to, i64 wall) {
    p = buf + HEAD;
    full = false;
    put(tag::MsgType, type).put(tag::MsgSeqNum, seq).put(tag::SenderCompID, from).put(tag::TargetCompID, to);
    return time(tag::SendingTime, wall);
  }
  Writer& put(int t, string_view v) {
    if (!room(v.size())) return *this;
    name(t);
    std::memcpy(p, v.data(), v.size());
    p += v.size();
    *p++ = SOH;
    return *this;
  }
  Writer& put(int t, const char* v) { return put(t, string_view(v)); }
  Writer& put(int t, char v) { return put(t, string_view(&v, 1)); }
  template <class Int>
    requires(std::is_integral_v<Int> && !std::is_same_v<Int, char> && !std::is_same_v<Int, bool>)
  Writer& put(int t, Int v) {
    if (!room(20)) return *this;
    name(t);
    p = put_uint(p, u64(v));
    *p++ = SOH;
    return *this;
  }
  Writer& price(int t, i64 v) {  // two decimals, or more if they're needed: 10.02, 10.0225
    if (!room(20)) return *this;
    name(t);
    p = put_uint(p, u64(v / PX));
    *p++ = '.';
    p = put_digits(p, u64(v % PX), 4);
    for (int i = 0; i < 2 && p[-1] == '0'; ++i) --p;
    *p++ = SOH;
    return *this;
  }
  Writer& time(int t, i64 wall) {
    if (!room(STAMP)) return *this;
    name(t);
    p = put_time(p, wall);
    *p++ = SOH;
    return *this;
  }
  Writer& body(string_view fields) {  // fields that were written earlier
    if (!room(fields.size())) return *this;
    std::memcpy(p, fields.data(), fields.size());
    p += fields.size();
    return *this;
  }
  string_view fields() const { return {buf + HEAD, std::size_t(p - (buf + HEAD))}; }
  bool ok() const { return !full; }

  string_view finish() {
    char head[HEAD];
    std::memcpy(head, "8=FIX.4.4\x01" "9=", 12);
    char* q = put_uint(head + 12, fields().size());
    *q++ = SOH;
    std::size_t n = std::size_t(q - head);
    char* s = buf + HEAD - n;
    std::memcpy(s, head, n);
    u8 sum = checksum({s, std::size_t(p - s)});
    std::memcpy(p, "10=", 3);
    p = put_digits(p + 3, sum, 3);
    *p++ = SOH;
    return {s, std::size_t(p - s)};
  }
};

}  // namespace bf
