#!/usr/bin/env python3
"""Runs the real exchange and three real clients, and keeps killing them with kill -9 while they trade.
Afterwards everyone's own journal has to tell the same story."""
import os, random, signal, socket, subprocess, sys, tempfile, time

SECONDS = float(sys.argv[1]) if len(sys.argv) > 1 else 10
ORDERS = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
PROGRAM = os.environ.get("BREAKFIX", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "bin", "breakfix"))
seed = int(sys.argv[3]) if len(sys.argv) > 3 else random.randrange(1 << 30)
random.seed(seed)

folder = tempfile.mkdtemp(prefix="kill9-")
members = os.path.join(folder, "members.txt")
names = ["T1", "T2", "T3"]
with open(members, "w") as f:
    f.writelines(f"{n} secret-{n}\n" for n in names)
with socket.socket() as s:  # let the system pick a free port
    s.bind(("127.0.0.1", 0))
    port = str(s.getsockname()[1])

running, kills, starts = {}, 0, 0


def start(name):
    global starts
    starts += 1
    log = open(os.path.join(folder, name + ".out"), "a")
    if name == "exchange":
        command = [PROGRAM, "serve", "--members", members, "--journal", "exchange.log", "--port", port]
    else:
        pace = str(int(SECONDS * 1e6 / ORDERS * 0.7))  # so that they're still busy when the last blow falls
        command = [PROGRAM, "trade", name, "--port", port, "--auto", str(ORDERS), "--pace-us", pace, "--beat", "2"]
    env = dict(os.environ, BREAKFIX_PASSWORD="secret-" + name)
    running[name] = subprocess.Popen(command, cwd=folder, env=env, stdout=log, stderr=log)


try:
    for name in ["exchange"] + names:
        start(name)
    end = time.time() + SECONDS
    down = {}  # who is dead, and when they come back
    while time.time() < end:
        time.sleep(random.uniform(0.005, 0.12))
        for name in [n for n, t in down.items() if t <= time.time()]:
            del down[name]
            start(name)
        victim = random.choice(["exchange", "exchange"] + names)
        if victim not in down and running[victim].poll() is None and random.random() < 0.6:
            running[victim].send_signal(signal.SIGKILL)
            running[victim].wait()
            kills += 1
            down[victim] = time.time() + random.uniform(0, 0.4)
    for name in down:
        start(name)

    print(f"seed {seed}: {kills} kills in {SECONDS:.0f} seconds. Waiting for everyone to finish.")
    limit = time.time() + 40
    for last in (False, True):  # the last blow may have fallen just as someone said goodbye. So everyone logs on once more, like the next morning
        for name in names:
            try:
                code = running[name].wait(max(1, limit - time.time()))
            except subprocess.TimeoutExpired:
                sys.exit(f"BROKEN: {name} is still waiting for an answer it should have had. See {folder}")
            if code != 0:
                sys.exit(f"BROKEN: {name} failed. See {folder}")
            if not last:
                start(name)
    running["exchange"].terminate()
    running["exchange"].wait(10)

    for name in names:
        print("  " + open(os.path.join(folder, name + ".out")).read().strip().splitlines()[-1])
    sizes = ", ".join(f"{n} {os.path.getsize(os.path.join(folder, n + '.log')) / 1e6:.1f} MB" for n in ["exchange"] + names)
    print(f"  journals: {sizes}")
    result = subprocess.run([PROGRAM, "check", "--members", members, "exchange.log"] + [n + ".log" for n in names], cwd=folder, capture_output=True, text=True)
    print(result.stdout.strip() or result.stderr.strip())
    sys.exit(result.returncode)
finally:
    for p in running.values():
        if p.poll() is None:
            p.kill()
