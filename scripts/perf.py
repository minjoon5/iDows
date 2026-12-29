#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Where the time goes while iOS animates: scripts/perf.py [SECONDS], with iOS up and unlocked.

Turns the Home Screen's pages back and forth (12 s), then opens and closes Control Center, which has
glass over a blur (12 s), and prints for each the frames iOS drew, the busiest threads, how long each
waited for a processor, and what the GPU took. In WSL it also puts
that in Windows' clipboard. Names of programs, counts and times alone.
"""
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
STATE = os.environ.get("IDROID_LOCAL_DIR", os.path.join(REPO, "work/local"))
PANEL = int(os.environ.get("IDROID_PANEL_PORT", "27042"))
FRAME, FRAME_IN_PLACE, IN_PLACE, FRAME_DONE = (int.from_bytes(tag, "little") for tag in (b"IDFB", b"IDFR", b"IDFS", b"IDFD"))


def threads():
    """{(pid, tid): (program, thread, user s, system s, waited s, sleeps)} of this user's processes."""
    tick, seen = os.sysconf("SC_CLK_TCK"), {}
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            if os.stat(f"/proc/{pid}").st_uid != os.getuid():
                continue
            program = open(f"/proc/{pid}/comm").read().strip()
            for tid in os.listdir(f"/proc/{pid}/task"):
                at = f"/proc/{pid}/task/{tid}/"
                stat = open(at + "stat").read()
                fields = stat[stat.rindex(")") + 2:].split()
                waited = int(open(at + "schedstat").read().split()[1]) / 1e9
                sleeps = int(re.search(r"^voluntary_ctxt_switches:\s*(\d+)", open(at + "status").read(), re.M)[1])
                seen[pid, tid] = (program, stat[stat.index("(") + 1:stat.rindex(")")],
                                  int(fields[11]) / tick, int(fields[12]) / tick, waited, sleeps)
        except (OSError, ValueError, TypeError):
            continue  # it ended
    return seen


def windows_cpu():
    """The processor seconds of the GPU's process on Windows, or None."""
    if not shutil.which("powershell.exe"):
        return None
    out = subprocess.run(["powershell.exe", "-NoProfile", "-Command", "(Get-Process gpu-device).TotalProcessorTime.TotalSeconds"],
                         capture_output=True, text=True, cwd="/mnt/c").stdout.strip().replace(",", ".")
    try:
        return float(out)
    except ValueError:
        return None


PAGES = (("0.85", "0.6", "0.15", "0.6", "0.25"), ("0.15", "0.6", "0.85", "0.6", "0.25"))
CONTROL_CENTER = (("0.93", "0.002", "0.9", "0.5", "0.4"), ("0.5", "0.97", "0.5", "0.4", "0.3"))


def measure(name, swipes, seconds):
    log = os.path.join(STATE, "gpu-host.log")
    start = os.path.getsize(log) if os.path.exists(log) else 0
    rates, done = [], threading.Event()

    def watch():
        """Counts the frames, as a client of the panel link that has them in place (kernel/hostlink.h)."""
        try:
            with socket.create_connection(("127.0.0.1", PANEL), timeout=2) as link:
                link.sendall(struct.pack("<5I", IN_PLACE, 1, 0, 0, 0))
                link.settimeout(0.1)
                got, last, drawn, since = bytearray(), None, 0, time.monotonic()
                while not done.is_set():
                    try:
                        more = link.recv(1 << 20)
                        if not more:
                            return
                        got += more
                    except TimeoutError:
                        pass
                    while len(got) >= 16:
                        magic, w, h, n = struct.unpack_from("<4I", got)
                        size = {FRAME: 16 + w * h * 4, FRAME_IN_PLACE: 32}.get(magic, 16)
                        if len(got) < size:
                            break
                        del got[:size]
                        if size > 16:
                            drawn += (n - last) & 0xFFFFFFFF if last is not None else 0
                            last = n
                        if magic == FRAME_IN_PLACE:
                            link.sendall(struct.pack("<5I", FRAME_DONE, n, 0, 0, 0))
                    if (now := time.monotonic()) - since >= 0.5:
                        rates.append(round(drawn / (now - since)))
                        drawn, since = 0, now
        except OSError as error:
            rates.append(f"(no panel link: {error})")

    def turn():
        while not done.is_set():
            for swipe in swipes:
                subprocess.run([sys.executable, os.path.join(REPO, "tools/panel.py"), "swipe", *swipe],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                time.sleep(0.4)

    lines = [f"== {name}", f"{os.cpu_count()} processors, load {os.getloadavg()[0]:.1f}"]
    jobs = [threading.Thread(target=f) for f in (watch, turn)]
    windows = windows_cpu()
    for job in jobs:
        job.start()
    time.sleep(1.5)
    before, t0 = threads(), time.monotonic()
    time.sleep(seconds)
    after, took = threads(), time.monotonic() - t0
    done.set()
    for job in jobs:
        job.join()
    now = windows_cpu()
    lines.append(f"iOS drew (frames/s, each half second): {' '.join(map(str, rates))}")
    if windows is not None and now is not None:
        lines.append(f"gpu-device.exe on Windows: {now - windows:.1f} s of processor over about {took + 3:.0f} s")
    rows = []
    for key, new in after.items():
        old = before.get(key, new[:2] + (0, 0, 0, 0))
        rows.append((new[0], new[1], *(100 * (new[i] - old[i]) / took for i in (2, 3, 4)), (new[5] - old[5]) / took, key[1]))
    lines.append(f"all threads: {sum(r[2] for r in rows):.0f}% user, {sum(r[3] for r in rows):.0f}% system, {sum(r[4] for r in rows):.0f}% waiting for a processor (100% is one processor)")
    lines.append(f"{'program':<16} {'thread':<16} {'tid':>7} {'user%':>6} {'sys%':>6} {'wait%':>6} {'sleeps/s':>8}")
    for r in sorted(rows, key=lambda r: -(r[2] + r[3]))[:20]:
        lines.append(f"{r[0]:<16} {r[1]:<16} {r[6]:>7} {r[2]:6.1f} {r[3]:6.1f} {r[4]:6.1f} {r[5]:8.0f}")
    if os.path.exists(log):
        with open(log, errors="replace") as f:
            f.seek(start)
            lines += [line.strip()[:300] for line in f if re.search(r"gpu-host: (the GPU|wire|calls|delivery)|passes over", line)][-14:]
    return "\n".join(lines) + "\n"


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 12.0
    text = time.strftime("%F %T\n") + measure("the Home Screen's pages", PAGES, seconds)
    time.sleep(1)
    text += measure("Control Center", CONTROL_CENTER, seconds)
    print(text)
    if shutil.which("clip.exe"):
        subprocess.run(["clip.exe"], input=text.encode())
        print("All of the above is in Windows' clipboard: paste it (Ctrl+V) where it is asked for.")


main()
