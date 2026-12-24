# breakfix

[![tests](https://github.com/Saiharshaa/breakfix/actions/workflows/ci.yml/badge.svg)](https://github.com/Saiharshaa/breakfix/actions/workflows/ci.yml)

**A small stock exchange that doesn't lose orders, and a simulator that does its worst to make it.**

[![Someone pulls out a trader's cable, then crashes the exchange. Both come back, and everyone's books agree.](docs/demo.gif)](https://saiharshaa.github.io/breakfix/)

**[Try it in your browser](https://saiharshaa.github.io/breakfix/).** The page runs the same code. Pull a cable, crash the exchange, or plant a bug and watch the simulator find it.

Trading firms and exchanges talk to each other in FIX. Every message has a number, and when something goes wrong, the
two sides have to work out exactly what the other one missed. On a good day that's easy. The hard part is the cable
that comes out between an order and its answer, the crash in the middle of a save, the clock that's put back, the disk
that forgets.

breakfix is an exchange and its clients in C++20, written from scratch without any libraries. The same code runs in two
places: on real sockets and disks, and inside a simulator that breaks the network, the disks and the clocks at random.
Afterwards, every client's own record of the day has to match the exchange's, to the last share and cent.

| | |
|---|---|
| **27 million random storms** | 7.9 billion orders, 184 million disasters, 16.8 million recoveries from a journal. Everyone's books agreed. The first 40,000 take 11 seconds on a laptop. |
| **25 of 25 planted bugs** | Found by the simulator. The official FIX session tests, which don't cover crashes, find 12. |
| **60 `kill -9`s in 10 seconds** | The real programs on real sockets. 6,000 orders later, nothing was lost and nothing happened twice. |
| **292 ns for a message** | With its answers and its journal entry, at the median on one core. No memory is allocated. |
| **The same on Linux, a Mac and in a browser** | One seed gives the same run on all three, and the same story about it, to the last character. Every push is checked for that. |

For the client's side of the same connection, see [counterparty-lab](https://github.com/Saiharshaa/counterparty-lab).
It takes a FIX client's safeguards away one at a time and measures what goes wrong.

## How an order survives

1. **Write it down first.** Whatever arrives goes into a journal, the journal goes to disk, and only then does anyone
   get an answer. Nobody is ever told something that a crash could undo.
2. **Number everything.** If 17 arrives and 14 was next, ask for 14 onwards. FIX's rules about gaps, repeats and
   resending all follow from that.
3. **After a crash, read it all again.** The exchange is a pure function of its journal: the same events lead to the
   same state and the same messages, byte for byte. So a recovery is nothing but a replay. The clients work the same way.

LMAX, a real exchange, is built on the same idea. Martin Fowler's
[description of it](https://martinfowler.com/articles/lmax.html) is a good place to read more.

## The simulator

`storm` runs the exchange and two to four clients in one thread, on a pretend network with pretend disks and clocks.
A single number decides everything that happens, so every run can be repeated exactly, on any machine. The idea comes
from [FoundationDB](https://apple.github.io/foundationdb/testing.html).

| What goes wrong | |
|---|---|
| The network | A connection breaks. A cable is pulled out, and nobody is told. Everything stands still, then arrives at once. One bit flips. |
| The machines | A program crashes, at any moment or right in the middle of a save. It stops responding for a while. A disk gets slow, or loses a bit of something it stored long ago. |
| The people | Someone changes the clock. Someone logs out. A stranger connects and talks nonsense. |

Each storm leaves out some of these at random, because the loud ones would hide the quiet ones
([swarm testing](https://users.cs.utah.edu/~regehr/papers/swarm12.pdf)). And whatever happens:

- One number never stands for two different messages, and skipping numbers never hides a real message.
- Every message has all the fields that FIX 4.4 requires.
- For every order, client and exchange have the same status, the same number of shares and the same money.
- A second matching engine, written as simply as possible, comes up with the same trades.
- Reading the journal again gives exactly the same state.
- Everyone gets back to work in the end.

When a rule breaks, `shrink` removes everything that isn't needed. Below, someone "forgot" to wait for the disk before
answering. The storm that caught it had 5 disasters and 4 clients. One crash and one client turned out to be enough:

![The exchange confirms an order as message 2, crashes, and has forgotten it when it comes back. Its next message is number 2 again.](docs/bug.png)

## Would it notice a mistake?

"It found nothing" only means something if it can find things. So there are 25 mistakes in the code that can be switched
on, one at a time. In a normal build the compiler removes every trace of them.

The simulator finds all 25. Of the 16 about FIX sessions, the 48 tests based on the
[official list](https://www.onixs.biz/fix-dictionary/FIXT1.1/section_test_cases.html) find 11. The other nine are about
crashes and matching. That list was never meant to cover those, and here it finds one.

<details>
<summary>All 25, and the storm in which each was noticed</summary>

| `--bug` | The mistake | Noticed in storm | Official tests |
|---|---|---:|---|
| `sends_before_disk` | The exchange confirms an order before its journal is on disk. A crash in between forgets an order the client was told about. | 3 |  |
| `heartbeats_skip_disk` | Only orders wait for the disk. After a crash the number of a lost heartbeat is used again, for a different message. | 67 |  |
| `keeps_torn_tail` | After a crash the last record can be cut short. If it isn't removed, everything written after it can't be read next time. | 3 |  |
| `guesses` | The disk has lost something from the middle of the journal. The engine drops everything after it and carries on as if nothing happened. | 1 |  |
| `forgets_restart` | The restart itself isn't written to the journal, so the next recovery replays a different history. | 3 |  |
| `ignores_gap` | Message 17 arrives when 14 was expected. The engine takes 17 and never asks for 14 to 16. | 2 | noticed |
| `works_ahead` | It handles message 17 at once and asks for 14 onwards, so 17 is handled twice. | 2 | noticed |
| `refuses_early` | An order arrives after a gap, with a bad clock. It's refused at once, then accepted when it's resent. The client had written it off. | 86 |  |
| `drops_resent` | PossDupFlag=Y means a message may be a repeat. The engine drops it even when it's the one that was missing. | 1 | noticed |
| `logon_hides_gap` | After reconnecting, the engine jumps to the other side's number and never asks for what it missed. | 2 | noticed |
| `late_fill_rewinds` | An old gap fill arrives late and moves the expected number back, so finished messages are handled again. | 423 | noticed |
| `asks_only_once` | It asks for the missing messages, the answer gets damaged, and it waits for ever. | 55 |  |
| `no_dup_flag` | Resent messages aren't marked as possible repeats, so the other side thinks the numbers are broken and hangs up. | 2 | noticed |
| `no_original_time` | Resent messages lack OrigSendingTime, so the other side has to reject them, and a fill is lost. | 2 | noticed |
| `first_sent_tomorrow` | The clock is put back, then a fill is sent again. Its first sending time is now later than its second, so the rules say to refuse it. | 17 |  |
| `fills_too_far` | The message that says "nothing important here" also covers a real one. | 1 | noticed |
| `zero_means_none` | EndSeqNo=0 means "everything after". The engine reads it as "nothing". | 2 | noticed |
| `wont_answer_early` | Both sides miss something and ask at the same time. Each waits for the other to go first. | 2 | noticed |
| `reject_is_forgotten` | A Reject gets lost and is skipped when resending, so the client never hears that its order was refused. | 27 |  |
| `never_hangs_up` | Someone pulls out the cable. Without a time limit, the client waits for ever on a dead line. | 3 | noticed |
| `client_checks_clock` | The exchange's clock is wrong, so the client rejects a real fill and never learns that it traded. | 13 |  |
| `newest_first` | Two orders wait at the same price. The one that came last trades first. | 2 |  |
| `wrong_best_price` | A buyer gets the most expensive seller, not the cheapest. | 2 |  |
| `maker_keeps_size` | An order that was partly filled keeps its full size in the book. | 2 | noticed |
| `cancel_forgets_fills` | An order is partly filled, then cancelled. The record says nothing was filled. | 2 |  |

</details>

## What went wrong along the way

The simulator also found mistakes that nobody had planted. Two of them would have left client and exchange with
different books:

- **The clock that's put back** (storm 25). A fill gets lost. Before it's sent again, someone puts the exchange's clock
  back, so now it was first sent *after* it was sent again. FIX says to refuse a message like that. The client did, and
  never heard about its trade. Now a repeat never claims to have been first sent in the future.
- **Refused, then accepted** (storm 433). An order arrived too early, after a gap, with a bad timestamp. It was refused
  at once. When it came again in its proper place, the timestamp was fine, and it was accepted. The client had already
  written it off. Now nothing is judged before its turn.

A third one took a server and some patience:

- **The simulator broke its own promise** (storms 325,731 and 359,641, after 325,730 clean ones). The exchange started
  with a damaged journal and didn't notice. It couldn't have: damage in the very last save looks exactly like a crash in
  the middle of it, so the simulator is supposed to leave that part of the disk alone. After a crash it had lost track of
  where the last save began. These storms are now repeated with every test.

And once more, after 3,955,924 clean ones:

- **A hello that arrived 12 seconds late** (storm 3,955,925). A trader's logon got stuck in the network. The trader gave
  up, connected again and carried on with higher numbers. Then the old logon arrived after all, on the old connection,
  with its old number. Closing a TCP connection doesn't take back what was already sent. The exchange refused it the way
  FIX says, with "MsgSeqNum too low". The simulator had a rule that two healthy sides never say that to each other. The
  rule was wrong: the message was old, but nobody had forgotten anything. Now it only counts on the connection that the
  trader is using. The 23 million storms after it found nothing.

A fourth only showed up in a browser:

- **Five looked smaller than four.** To compare two storms, the shrinker multiplied the number of faults by a billion. A
  browser counts sizes in 32 bits, where five billion doesn't fit. So there, a storm with five faults seemed smaller than
  one with four, and nothing was ever left out. The test had only asked that a storm didn't get bigger. Now one number
  sums up everything the page can be told, and Linux, a Mac and the browser have to agree on it with every push.

And one that no storm could find. Cancels were missing a field that FIX 4.4 requires, and a refused cancel said order `0`
where the standard asks for `NONE`. Both sides were written together, so they agreed with each other. It took reading
the dictionary field by field. After that, required fields became one of the rules above.

## How fast it is

| | MacBook Air, M5 | Small virtual server, AMD EPYC |
|---|---:|---:|
| One message with its answers, median | 292 ns | 1.6 µs |
| The slowest 1% take longer than | 1.3 µs | 6.9 µs |
| Messages a second, on one core | 2.4 million | 0.4 million |
| Reading 500,000 events again after a crash | 0.25 s | 1.6 s |
| From order to answer over a local socket, without waiting for the disk | 17 µs | 315 µs |
| The same trip to a program that only echoes | 13 µs | 359 µs |
| From order to answer, saved to disk first | 4.0 ms | 1.9 ms |

Two things stand out. The operating system takes far longer to wake a program up than the exchange takes to think. And
the disk takes longer than everything else together, which is the price of the first rule. Everything that arrives
during one save goes into the next, so orders wait for the disk together and not one after the other.

On the server, touching all the memory before opening cut the slowest 1% from about 12 to 7 µs. There, every new page
of memory costs 4 µs. `bin/bench` measures all of this.

## Run it

It needs a C++20 compiler, and Python for one of the tests.

```
make             # everything
make test        # all the tests, in a minute or two
make compare     # the 25 bugs: official tests against the simulator
```

An exchange and a trader, in two terminals:

```
printf 'ALICE secret1\nBOB secret2\n' > members.txt
bin/breakfix serve --members members.txt

BREAKFIX_PASSWORD=secret1 bin/breakfix trade ALICE
> buy 100 NOVA 20.00
```

Kill either one with `kill -9` and start it again. When both have stopped, compare their records or read one:

```
bin/breakfix check --members members.txt exchange.log ALICE.log
bin/breakfix show exchange.log
```

The simulator:

```
bin/storm run --runs 40000
bin/storm replay 7                                      # the story of storm 7, message by message
bin/storm-bugs bugs                                     # plant every bug
bin/storm-bugs shrink 3 --bug sends_before_disk         # the picture above
```

`make web` compiles the simulator to WebAssembly for the page in `web/`, and `make show` puts the page on http://localhost:8123. The first needs [Emscripten](https://emscripten.org).

## What it doesn't do

- **Start a new day.** Sessions go on for ever. Real ones go back to number 1 every day or week.
- **Forget.** The journal only grows, and a recovery reads all of it.
- **Drop old orders.** What's typed while the line is down is sent when it's back, however long that took.
- **Encrypt.** Passwords and orders are readable on the wire, and in the journal.
- **Stop a client from trading with itself.**
- **Tell damage from a crash in the very last save.** Nothing in the journal says whether that save had finished.

Two warnings about the tests. The code for sockets and files (`src/host.hpp`) doesn't run in the simulator, so only the
`kill -9` test covers it, and a killed program isn't a power cut. And both sides come from the same hand, so they may
share a misunderstanding of FIX. A test against another engine would show that.

## Where things are

| | |
|---|---|
| `src/session.hpp` | One FIX session: numbers, gaps, resending, heartbeats. The comments name the official test cases |
| `src/book.hpp`, `src/exchange.hpp`, `src/trader.hpp` | The order book, the exchange, and a client |
| `src/node.hpp`, `src/host.hpp` | The journal, and the real sockets and files |
| `src/sim.hpp`, `src/rules.hpp`, `src/shrink.hpp` | The simulator, the rules it checks, and how a storm gets smaller |
| `src/bugs.hpp` | The 25 planted bugs |
| `tests/` | The official session cases, the parts, hostile input, and `kill -9` |
| `web/` | The page |
| `.github/workflows/ci.yml` | What GitHub runs on every push: all tests on Linux and on a Mac, and the browser build. From `main`, the page that was tested then goes online |

## Sources

- [FIX session-level test cases](https://www.onixs.biz/fix-dictionary/FIXT1.1/section_test_cases.html), which are now
  [ISO 3531-3](https://standards.iteh.ai/catalog/standards/iso/404d949f-24ff-4e39-af2c-a7dfab30314b/iso-3531-3-2022),
  and the [FIX 4.4 dictionary](https://www.onixs.biz/fix-dictionary/4.4/msgType_8_8.html)
- [FoundationDB: Simulation and Testing](https://apple.github.io/foundationdb/testing.html)
- [Swarm Testing](https://users.cs.utah.edu/~regehr/papers/swarm12.pdf), Groce, Zhang, Eide, Chen and Regehr, ISSTA 2012
- [The LMAX Architecture](https://martinfowler.com/articles/lmax.html), Martin Fowler
- [Fsync Errors](https://wiki.postgresql.org/wiki/Fsync_Errors), PostgreSQL wiki. After a failed save, trying again can
  report success although the data is gone. That's why breakfix stops at once
