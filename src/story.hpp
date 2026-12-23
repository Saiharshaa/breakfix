// Says what a FIX message means, in a few plain words. For the story of a run, on the screen and on the web page.
#pragma once
#include "fix.hpp"

namespace bf {

inline const char* type_name(string_view type) {
  if (type.size() != 1) return "Unknown";
  switch (type[0]) {
    case '0': return "Heartbeat";
    case '1': return "TestRequest";
    case '2': return "ResendRequest";
    case '3': return "Reject";
    case '4': return "SequenceReset";
    case '5': return "Logout";
    case '8': return "ExecutionReport";
    case '9': return "CancelReject";
    case 'A': return "Logon";
    case 'D': return "NewOrder";
    case 'F': return "Cancel";
    case 'j': return "BusinessReject";
    default: return "Unknown";
  }
}

inline std::string describe(const Msg& m) {
  auto s = [&](int t) { return std::string(m[t]); };
  auto side = [&] { return m[tag::Side] == "1" ? "buy " : "sell "; };
  std::string id = s(tag::ClOrdID), text = s(tag::Text), out;
  switch (m.type.size() == 1 ? m.type[0] : '?') {
    case '0': out = m.has(tag::TestReqID) ? "yes, still here" : "still here"; break;
    case '1': out = "are you still there?"; break;
    case '2': out = "I'm missing " + s(tag::BeginSeqNo) + (m.num(tag::EndSeqNo) ? " to " + s(tag::EndSeqNo) : " and up. Send again"); break;
    case '3': out = "I refuse message " + s(tag::RefSeqNum) + ": " + text; break;
    case '4': out = m.yes(tag::GapFillFlag) ? "nothing important up to " + std::to_string(m.num(tag::NewSeqNo) - 1) : "jump to " + s(tag::NewSeqNo); break;
    case '5': out = "goodbye" + (text.empty() ? "" : ": " + text); break;
    case 'A': out = "hello"; break;
    case 'D':
      out = side() + s(tag::OrderQty) + " " + s(tag::Symbol) + (m.has(tag::Price) ? " at " + s(tag::Price) : " at any price");
      if (m[tag::TimeInForce] == "3") out += ", now or never";
      out += " (" + id + ")";
      break;
    case 'F': out = "cancel " + s(tag::OrigClOrdID); break;
    case '8':
      switch (m[tag::ExecType].empty() ? '?' : m[tag::ExecType][0]) {
        case '0': out = "got your order " + id; break;
        case 'F': out = id + ": " + (m[tag::Side] == "1" ? "bought " : "sold ") + s(tag::LastQty) + " at " + s(tag::LastPx) + ", " + s(tag::LeavesQty) + " left"; break;
        case '4': out = (m.has(tag::OrigClOrdID) ? s(tag::OrigClOrdID) + " is cancelled" : id + ": the rest is cancelled"); break;
        case '8': out = "order " + id + " refused: " + text; break;
        default: out = "news about " + id;
      }
      break;
    case '9': out = "can't cancel " + s(tag::OrigClOrdID) + ": " + text; break;
    case 'j': out = "I can't handle message " + s(tag::RefSeqNum) + ": " + text; break;
    default: out = "?";
  }
  if (m.yes(tag::PossDupFlag) && m.type != "4") out += " (sent again)";
  return out;
}

}  // namespace bf
