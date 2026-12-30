#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Notes what iOS does when its screen stands still: scripts/stalls.py DIR PID, which scripts/boot.sh
starts with the window and which ends with process PID (gpu-host).

When the window tells of a touch that no frame followed (DIR/gpu-host.log), it looks at the system twice,
two seconds apart, and adds to DIR/stalls.log how much processors, memory and disk were waited for, which
threads were busy and which waited for the disk. scripts/diag.sh prints the last of it. Names of
programs, counts and times alone.
"""
import os
import re
import sys
import time

TICK = os.sysconf("SC_CLK_TCK")
KEEP = 256 << 10  # of the log


def pressure():
    out = []
    for what in ("cpu", "memory", "io"):
        try:
            with open("/proc/pressure/" + what) as f:
                for line in f:
                    m = re.match(r"(\w+) avg10=(\S+)", line)
                    out.append("%s %s %s%%" % (what, m[1], m[2]))
        except OSError:
            pass
    return ", ".join(out)


def memory():
    with open("/proc/meminfo") as f:
        have = dict(line.split(":") for line in f)
    return ", ".join("%s %d MB" % (k, int(have[k].split()[0]) // 1024) for k in ("MemAvailable", "SwapFree", "Dirty", "Writeback"))


def threads():
    """{(pid, tid): (program, thread, state, processor s, waited s)} of this user's processes."""
    seen = {}
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            if os.stat("/proc/" + pid).st_uid != os.getuid():
                continue
            with open("/proc/%s/comm" % pid) as f:
                program = f.read().strip()
            for tid in os.listdir("/proc/%s/task" % pid):
                at = "/proc/%s/task/%s/" % (pid, tid)
                with open(at + "stat") as f:
                    stat = f.read()
                fields = stat[stat.rindex(")") + 2:].split()
                with open(at + "schedstat") as f:
                    waited = int(f.read().split()[1]) / 1e9
                seen[pid, tid] = (program, stat[stat.index("(") + 1:stat.rindex(")")], fields[0],
                                  (int(fields[11]) + int(fields[12])) / TICK, waited)
        except (OSError, ValueError, IndexError):
            continue  # it ended
    return seen


def look(why, seconds=2):
    before, since = threads(), time.monotonic()
    time.sleep(seconds)
    after = threads()
    since = time.monotonic() - since
    lines = ["== %s: %s" % (time.strftime("%F %T"), why), pressure(), memory(), "load " + open("/proc/loadavg").read().strip()]
    rows = []
    for key, (program, name, state, used, waited) in after.items():
        if key in before:
            rows.append((used - before[key][3], waited - before[key][4], program, name, key[0]))
    lines.append("busy threads (of a processor, waiting for one, program, thread, pid):")
    for used, waited, program, name, pid in sorted(rows, reverse=True)[:12]:
        if used > 0.02 or waited > 0.1:
            lines.append("  %3.0f%% %3.0f%%  %s  %s  %s" % (used / since * 100, waited / since * 100, program, name, pid))
    # (a thread in both looks, so for long)
    stuck = sorted({"%s/%s (%s)" % (v[0], v[1], k[0]) for k, v in after.items() if v[2] == "D" and before.get(k, "   ")[2] == "D"})
    if stuck:
        lines.append("waited for the disk: " + ", ".join(stuck[:20]))
    return "\n".join(lines) + "\n"


def note(path, text):
    try:
        with open(path, "rb") as f:
            old = f.read()[-KEEP:]
    except OSError:
        old = b""
    with open(path + ".new", "wb") as f:
        f.write(old + text.encode("utf-8", "replace"))
    os.replace(path + ".new", path)


def main():
    home, pid = sys.argv[1:]
    log = os.path.join(home, "gpu-host.log")
    at = os.path.getsize(log) if os.path.exists(log) else 0
    rest = b""
    while os.path.isdir("/proc/" + pid):
        time.sleep(1)
        try:
            with open(log, "rb") as f:
                f.seek(at)
                new = f.read(1 << 20)
        except OSError:
            continue
        at += len(new)
        *lines, rest = (rest + new).split(b"\n")
        why = [line for line in lines if line.startswith(b"window: no frame")]
        if why:
            note(os.path.join(home, "stalls.log"), look(why[-1].decode("utf-8", "replace").strip()))


if __name__ == "__main__":
    main()
