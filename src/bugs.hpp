// Real mistakes that people make in FIX engines and exchanges, planted one at a time.
// If the simulator can't find one of these, its "no order was lost" means nothing.
// In a normal build bug() is always false and the compiler removes every trace of it.
#pragma once

namespace bf {

enum class Bug : int {
  none,
  // the journal
  sends_before_disk, heartbeats_skip_disk, keeps_torn_tail, guesses, forgets_restart,
  // sequence numbers
  ignores_gap, works_ahead, refuses_early, drops_resent, logon_hides_gap, late_fill_rewinds, asks_only_once,
  // resending
  no_dup_flag, no_original_time, first_sent_tomorrow, fills_too_far, zero_means_none, wont_answer_early, reject_is_forgotten,
  // connections and clocks
  never_hangs_up, client_checks_clock,
  // the order book
  newest_first, wrong_best_price, maker_keeps_size, cancel_forgets_fills,
  COUNT
};

struct BugStory {
  const char *name, *title, *story;
};

inline constexpr BugStory BUGS[] = {
    {"none", "No bug", "The engine as it should be."},
    {"sends_before_disk", "Answers before saving",
     "The exchange confirms an order before its journal is on disk. A crash in between forgets an order the client was told about."},
    {"heartbeats_skip_disk", "Thinks heartbeats don't matter",
     "Only orders wait for the disk. After a crash the number of a lost heartbeat is used again, for a different message."},
    {"keeps_torn_tail", "Leaves the half-written record",
     "After a crash the last record can be cut short. If it isn't removed, everything written after it can't be read next time."},
    {"guesses", "Starts with a damaged journal",
     "The disk has lost something from the middle of the journal. The engine drops everything after it and carries on as if nothing happened."},
    {"forgets_restart", "Doesn't note the restart",
     "The restart itself isn't written to the journal, so the next recovery replays a different history."},
    {"ignores_gap", "Ignores a gap",
     "Message 17 arrives when 14 was expected. The engine takes 17 and never asks for 14 to 16."},
    {"works_ahead", "Works ahead of the gap",
     "It handles message 17 at once and asks for 14 onwards, so 17 is handled twice."},
    {"refuses_early", "Refuses before its turn",
     "An order arrives after a gap, with a bad clock. It's refused at once, then accepted when it's resent. The client had written it off."},
    {"drops_resent", "Thinks resent means seen",
     "PossDupFlag=Y means a message may be a repeat. The engine drops it even when it's the one that was missing."},
    {"logon_hides_gap", "Trusts the number in the Logon",
     "After reconnecting, the engine jumps to the other side's number and never asks for what it missed."},
    {"late_fill_rewinds", "Goes backwards",
     "An old gap fill arrives late and moves the expected number back, so finished messages are handled again."},
    {"asks_only_once", "Asks only once",
     "It asks for the missing messages, the answer gets damaged, and it waits for ever."},
    {"no_dup_flag", "Resends without a warning",
     "Resent messages aren't marked as possible repeats, so the other side thinks the numbers are broken and hangs up."},
    {"no_original_time", "Forgets the first sending time",
     "Resent messages lack OrigSendingTime, so the other side has to reject them, and a fill is lost."},
    {"first_sent_tomorrow", "First sent in the future",
     "The clock is put back, then a fill is sent again. Its first sending time is now later than its second, so the rules say to refuse it."},
    {"fills_too_far", "Skips one too many",
     "The message that says \"nothing important here\" also covers a real one."},
    {"zero_means_none", "Misreads zero",
     "EndSeqNo=0 means \"everything after\". The engine reads it as \"nothing\"."},
    {"wont_answer_early", "Won't answer out of turn",
     "Both sides miss something and ask at the same time. Each waits for the other to go first."},
    {"reject_is_forgotten", "Doesn't repeat a rejection",
     "A Reject gets lost and is skipped when resending, so the client never hears that its order was refused."},
    {"never_hangs_up", "Never notices silence",
     "Someone pulls out the cable. Without a time limit, the client waits for ever on a dead line."},
    {"client_checks_clock", "Refuses a fill over the time",
     "The exchange's clock is wrong, so the client rejects a real fill and never learns that it traded."},
    {"newest_first", "Serves the newest first",
     "Two orders wait at the same price. The one that came last trades first."},
    {"wrong_best_price", "Picks the wrong price",
     "A buyer gets the most expensive seller, not the cheapest."},
    {"maker_keeps_size", "Sells the same shares twice",
     "An order that was partly filled keeps its full size in the book."},
    {"cancel_forgets_fills", "Cancel wipes out a fill",
     "An order is partly filled, then cancelled. The record says nothing was filled."},
};
static_assert(sizeof BUGS / sizeof *BUGS == unsigned(Bug::COUNT));

#ifdef BREAKFIX_BUGS
inline thread_local Bug planted = Bug::none;
inline bool bug(Bug b) { return planted == b; }
#else
constexpr bool bug(Bug) { return false; }
#endif

}  // namespace bf
