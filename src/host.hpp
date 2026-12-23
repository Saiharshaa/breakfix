// The real world: sockets, a journal on a real disk, and real clocks.
// This is the only part that the simulator doesn't run. It has its own version of each of these, with a mind to do harm.
#pragma once
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>

#include "node.hpp"

namespace bf {

[[noreturn]] inline void die(const std::string& what) {
  std::fprintf(stderr, "%s: %s\n", what.c_str(), std::strerror(errno));
  std::_Exit(1);
}

inline Time read_clocks() {
  timespec m, w;
  clock_gettime(CLOCK_MONOTONIC, &m);
  clock_gettime(CLOCK_REALTIME, &w);
  return {i64(m.tv_sec) * SEC + m.tv_nsec, i64(w.tv_sec) * SEC + w.tv_nsec};
}

// A file that only grows. When add() returns, the data is on the disk and would survive a power cut.
class Disk {
 public:
  std::size_t size = 0;
  bool careful = true;  // false: don't wait for the disk. Only for measuring what the waiting costs

  explicit Disk(const std::string& p) : path(p), fd(open(p.c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600)) {
    if (fd < 0) die("Can't open " + path);
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) die(path + " is in use by another process");
    std::string folder = path.find('/') == std::string::npos ? "." : path.substr(0, path.rfind('/') + 1);
    int d = open(folder.c_str(), O_RDONLY | O_CLOEXEC);  // a new file isn't safe until its folder is
    if (d >= 0) fsync(d), close(d);
  }
  Disk(const Disk&) = delete;
  ~Disk() { close(fd); }

  std::string read_all() {
    std::string all;
    char buf[1 << 16];
    for (ssize_t n; (n = pread(fd, buf, sizeof buf, off_t(all.size()))) != 0;) {
      if (n > 0) all.append(buf, std::size_t(n));
      else if (errno != EINTR) die("Can't read " + path);
    }
    size = all.size();
    return all;
  }
  void cut(std::size_t n) {
    if (n == size) return;
    if (ftruncate(fd, off_t(n)) != 0) die("Can't shorten " + path);
    size = n;
    sync();
  }
  void add(string_view s) {
    size += s.size();
    while (!s.empty()) {
      ssize_t n = write(fd, s.data(), s.size());
      if (n > 0) s.remove_prefix(std::size_t(n));
      else if (errno != EINTR) die("Can't write to " + path);
    }
    if (careful) sync();
  }

 private:
  std::string path;
  int fd;

  // If this fails, stop at once. After a failed sync the system may already have thrown the data away, and trying
  // again can report success. PostgreSQL found that out in 2018. Starting over and reading the journal is safe.
  void sync() {
#ifdef __APPLE__
    if (fcntl(fd, F_FULLFSYNC) == 0) return;  // on a Mac, fsync alone leaves the data in the drive's own memory
    if (fsync(fd) != 0) die("Can't save " + path);
#else
    if (fdatasync(fd) != 0) die("Can't save " + path);
#endif
  }
};

// Runs a node: takes in whatever has happened, writes it all down, saves, and only then answers.
template <class Node>
class Host {
 public:
  Node& node;
  Disk disk;
  u64 replayed = 0;

  Host(Node& n, const std::string& path, bool careful = true) : node(n), disk(path) {
    disk.careful = careful;
    std::string old = disk.read_all();
    journal::End end = journal::replay(old, [&](const Event& e) {
      node.apply(e, out);
      out.clear();
      ++replayed;
    });
    if (end.damaged) {
      std::fprintf(stderr, "%s is damaged at byte %zu, in a part that was already safe on disk.\n"
                           "Starting now would forget things that others were promised. Restore the file from a copy.\n", path.c_str(), end.at);
      std::_Exit(3);
    }
    if (end.at < old.size()) std::fprintf(stderr, "Dropped %zu bytes of an unfinished write.\n", old.size() - end.at);
    disk.cut(end.at);
    now = read_clocks();
    feed(Event::start, -1);
    commit();
  }
  ~Host() {
    for (auto& s : socks) close(s.fd);
    if (door >= 0) close(door);
  }

  void listen(const std::string& address, int port) {
    door = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(door, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(u16(port));
    if (inet_pton(AF_INET, address.c_str(), &a.sin_addr) != 1) errno = EINVAL, die("Bad address " + address);
    if (bind(door, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(door, 64) != 0) die("Can't listen on port " + std::to_string(port));
    prepare(door);
  }

  // Keeps a connection to this address: dials now, and again whenever it breaks.
  void call(const std::string& address, int port) {
    addrinfo want{}, *found = nullptr;
    want.ai_family = AF_INET;
    want.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(address.c_str(), std::to_string(port).c_str(), &want, &found) != 0 || !found) errno = EHOSTUNREACH, die("Can't find " + address);
    std::memcpy(&there, found->ai_addr, sizeof there);
    freeaddrinfo(found);
    dial_at = now.mono;
  }
  void stop_calling() { dial_at = NEVER, again = false; }

  void feed(Event::Kind kind, int conn, string_view data = {}) {
    Event e{kind, conn, now, data};
    journal::add(unsaved, e, disk.size);
    node.apply(e, out);
  }

  // One turn: wait until something happens, but no longer than this, and deal with all of it.
  void turn(i64 patience) {
    polls.clear();
    if (door >= 0) polls.push_back({door, POLLIN, 0});
    for (auto& s : socks) polls.push_back({s.fd, short((s.joining ? 0 : POLLIN) | (s.joining || s.sent < s.to_send.size() ? POLLOUT : 0)), 0});
    now = read_clocks();
    i64 until = std::min({now.mono + patience, node.deadline(), dial_at});
    for (auto& s : socks) until = std::min(until, s.give_up);
    i64 wait = std::max<i64>(0, until - now.mono);
    if (poll(polls.data(), nfds_t(polls.size()), int(std::min<i64>((wait + MS - 1) / MS, 1000))) < 0 && errno != EINTR) die("poll");
    now = read_clocks();

    std::size_t first = door >= 0 ? 1 : 0;
    for (std::size_t i = 0; i < socks.size(); ++i) look_at(socks[i], polls[first + i].revents);
    if (door >= 0 && polls[0].revents) let_in();
    if (node.deadline() <= now.mono) feed(Event::tick, -1);
    if (dial_at <= now.mono) dial();
    commit();
    std::erase_if(socks, [](const Sock& s) { return s.fd < 0; });
  }

  void commit() {
    if (unsaved.empty()) return;
    disk.add(unsaved);  // everyone who is waiting for an answer shares this one wait for the disk
    unsaved.clear();
    for (auto& i : out.items)
      if (Sock* s = find(i.conn)) {
        if (i.close) s->leaving = true, s->give_up = now.mono + 2 * SEC;
        else s->to_send.append(out.data(i));
      }
    out.clear();
    for (auto& s : socks)
      if (s.fd >= 0 && !s.joining) push(s);
  }

 private:
  using u16 = std::uint16_t;
  static constexpr std::size_t MOST_WAITING = 16 << 20;  // a client that doesn't read can't fill our memory
  static constexpr std::size_t MOST_SOCKETS = 200;  // a program on a Mac may only have 256 files open

  struct Sock {
    int fd, conn;
    bool joining = false;  // still being connected
    bool leaving = false;  // the node has hung up. Finish sending, then wait for the other side to close
    bool closed = false;   // we've told them that nothing more is coming
    i64 give_up = NEVER;
    std::string to_send{};
    std::size_t sent = 0;
  };
  std::vector<Sock> socks;
  std::vector<pollfd> polls;
  std::string unsaved;
  Outbox out;
  Time now;
  int door = -1, conns = 0;
  sockaddr_in there{};
  i64 dial_at = NEVER;
  bool again = true;

  static void prepare(int fd) {
    int yes = 1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);  // send small messages at once
  }
  Sock* find(int conn) {
    for (auto& s : socks)
      if (s.conn == conn && s.fd >= 0) return &s;
    return nullptr;
  }

  void let_in() {
    for (int fd; (fd = accept(door, nullptr, nullptr)) >= 0;) {
      if (socks.size() >= MOST_SOCKETS) {
        close(fd);
        continue;
      }
      prepare(fd);
      socks.push_back({fd, ++conns});
      feed(Event::connect, conns);
    }
  }

  void dial() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    prepare(fd);
    socks.push_back({fd, ++conns});
    Sock& s = socks.back();
    s.joining = true;
    s.give_up = now.mono + 5 * SEC;
    dial_at = NEVER;
    if (connect(fd, reinterpret_cast<sockaddr*>(&there), sizeof there) != 0 && errno != EINPROGRESS) gone(s);
  }

  void gone(Sock& s) {  // the connection is over, whoever ended it
    bool tell = !s.joining && !s.leaving;
    close(s.fd);
    s.fd = -1;
    if (tell) feed(Event::disconnect, s.conn);
    if (door < 0 && again) dial_at = now.mono + 200 * MS + std::rand() % 1000 * MS;  // not all at the same moment
  }

  void look_at(Sock& s, short what) {
    if (now.mono >= s.give_up) return gone(s);
    if (!what) return;
    if (s.joining) {
      int error = 0;
      socklen_t n = sizeof error;
      getsockopt(s.fd, SOL_SOCKET, SO_ERROR, &error, &n);
      if (error || (what & (POLLERR | POLLNVAL))) return gone(s);
      s.joining = false;
      s.give_up = NEVER;
      return feed(Event::connect, s.conn);
    }
    if (what & (POLLIN | POLLHUP | POLLERR)) {
      static thread_local char buf[1 << 16];
      ssize_t n = recv(s.fd, buf, sizeof buf, 0);
      if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) return gone(s);
      if (n > 0 && !s.leaving) feed(Event::bytes, s.conn, {buf, std::size_t(n)});
    }
    if (what & POLLOUT) push(s);
  }

  void push(Sock& s) {
    while (s.sent < s.to_send.size()) {
      ssize_t n = send(s.fd, s.to_send.data() + s.sent, s.to_send.size() - s.sent, 0);
      if (n > 0) s.sent += std::size_t(n);
      else if (errno == EAGAIN) break;
      else if (errno != EINTR) return;  // reading will notice that it's broken
    }
    if (s.sent == s.to_send.size()) s.to_send.clear(), s.sent = 0;
    else if (s.to_send.size() - s.sent > MOST_WAITING) shutdown(s.fd, SHUT_RDWR);
    // Hang up gently. If we just closed while something unread was waiting, the system would throw away our last words.
    if (s.leaving && s.to_send.empty() && !s.closed) s.closed = true, shutdown(s.fd, SHUT_WR);
  }
};

}  // namespace bf
