#!/usr/bin/env python3
"""Run the swperf benchmark through sw-wine and compare two result files.

  swperf.py run OUT.tsv [--runs 3] [group ...]     groups: sync mem msg ipc sys gdi gl (default: all)
  swperf.py compare BEFORE.tsv AFTER.tsv           ratio > 1 = AFTER is faster
  swperf.py cpu SECONDS [program.exe ...]          CPU use of the prefix's programs and its wineserver
  swperf.py calls STATFILE [SECONDS]               wineserver requests of a program started with SW_STAT=<prefix>
                                                   (file <prefix>.<pid>): so far, or during the next SECONDS

run uses WINEPREFIX and every SW_* setting of the calling shell, so two settings are compared with
  SW_SYNC=server swperf.py run a.tsv; SW_SYNC=ntsync swperf.py run b.tsv; swperf.py compare a.tsv b.tsv
(a setting that belongs to the wineserver only takes effect in a prefix whose server is not running).
On Windows run swperf.exe itself, save its output to a file, and give that file to compare.
Each value is the median of the runs; each run is already the best of 5. Standard library only.
"""
import os
import shutil
import statistics
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SW_WINE = os.environ.get("SW_WINE") or os.path.join(HERE, "..", "..", "bin", "sw-wine")
EXE = os.path.join(HERE, "..", "build", "swperf.exe")


def parse(lines):
    """{test: (value, unit)} from swperf.exe output; comment and stray lines are left out."""
    res = {}
    for ln in lines:
        p = ln.rstrip("\r\n").split("\t")
        if len(p) == 3 and not ln.startswith("#"):
            res[p[0]] = (float(p[1]), p[2])
    return res


def run(out, runs, groups):
    got, notes = {}, []
    for i in range(runs):
        p = subprocess.run([SW_WINE, "wine", EXE, *groups], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.DEVNULL, text=True, errors="replace", timeout=600)
        lines = p.stdout.splitlines()
        notes += [ln for ln in lines if ln.startswith("#") and ln not in notes]
        for k, (v, u) in parse(lines).items():
            got.setdefault(k, ([], u))[0].append(v)
        if not got:
            sys.exit("swperf.exe printed no results (exit code %d)" % p.returncode)
    with open(out, "w") as f:
        f.writelines(n + "\n" for n in notes)
        for k, (v, u) in got.items():
            f.write("%s\t%.4g\t%s\n" % (k, statistics.median(v), u))
    print(open(out).read(), end="")


def compare(a, b):
    with open(a) as f:
        ra = parse(f)
    with open(b) as f:
        rb = parse(f)
    print("%-32s %12s %12s  %s" % ("test", "before", "after", "speed-up"))
    for k in ra:
        if k in rb:
            (x, u), (y, _) = ra[k], rb[k]
            print("%-32s %9.4g %-2s %9.4g %-2s  %.2fx" % (k, x, u, y, u, x / y if y else 0))


def ticks(names):
    """{pid: (label, CPU seconds)} of this prefix's Windows programs and its wineserver."""
    hz, res = os.sysconf("SC_CLK_TCK"), {}
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                arg = f.read().split(b"\0")[0].decode("utf-8", "replace")
            with open("/proc/%s/stat" % pid) as f:
                st = f.read().rsplit(")", 1)[1].split()
        except OSError:
            continue
        label = "wineserver" if arg.endswith("wineserver") else arg.rsplit("\\", 1)[-1] if arg[1:3] == ":\\" else None
        if label and (not names or label == "wineserver" or label.lower() in names):
            res[pid] = (label, (int(st[11]) + int(st[12])) / hz)
    return res


def cpu(secs, names):
    a, t = ticks(names), time.time()
    time.sleep(secs)
    b, t = ticks(names), time.time() - t
    use = {}
    for pid, (label, s) in b.items():
        use[label] = use.get(label, 0) + s - a.get(pid, (label, s))[1]
    for label, s in sorted(use.items(), key=lambda x: -x[1]):
        print("%-28s %6.1f %% of one core" % (label, 100 * s / t))


def calls(path, secs):
    """Requests by number from tools/swfast.c's counters: {count, ns, answered without the server}."""
    def read():
        with open(path, "rb") as f:
            return struct.unpack("<3072Q", f.read(24576))
    server = os.path.realpath(shutil.which("wineserver") or sys.exit("no wineserver in PATH"))
    names = subprocess.run([sys.executable, "-I", os.path.join(HERE, "..", "server-requests.py"), "--all", server],
                           stdout=subprocess.PIPE, text=True, check=True).stdout.split()[1::2]
    a = (0,) * 3072
    if secs:
        a = read()
        time.sleep(secs)
    d = [y - x for x, y in zip(a, read())]
    rows = sorted(((d[i + 1] / 1e6, d[i], d[i + 2], names[i // 3] if i // 3 < len(names) else "?")
                   for i in range(0, 3072, 3) if d[i]), reverse=True)
    print("%-28s %9s %9s %9s %8s" % ("request", "count", "answered", "total ms", "us each"))
    for ms, n, ans, name in rows[:25] + [(sum(r[0] for r in rows), sum(r[1] for r in rows), sum(r[2] for r in rows), "all")]:
        print("%-28s %9d %9d %9.1f %8.2f" % (name, n, ans, ms, 1000 * ms / n if n else 0))


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == "run":
        n = 3
        if "--runs" in a:
            i = a.index("--runs")
            n = int(a[i + 1])
            del a[i:i + 2]
        run(a[1], n, a[2:])
    elif len(a) == 3 and a[0] == "compare":
        compare(a[1], a[2])
    elif len(a) >= 2 and a[0] == "cpu":
        cpu(float(a[1]), [x.lower() for x in a[2:]])
    elif len(a) in (2, 3) and a[0] == "calls":
        calls(a[1], float(a[2]) if len(a) == 3 else 0)
    else:
        sys.exit(__doc__)
