#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""The PC's Wi-Fi and Bluetooth for iOS. scripts/boot.sh starts it before ikernel:

  scripts/radio.py --home DIR --wifi SOCKET --bluetooth SOCKET [--windows radio.exe]

It connects to ikernel's Wi-Fi socket (kernel/wifi.h) and tells of the network, listens on the Bluetooth
one (kernel/bluetooth.cpp, connect_panel), and publishes the network's address in DIR/network-v4
(kernel/network_route.h). What only Windows knows comes from windows/radio.cs, which says what the
lines between the two are; without it iOS is on a network of the name iDows and has no Bluetooth.

A Bluetooth LE device's attributes are Windows' to discover, so iOS's ATT requests (Bluetooth Core,
Vol 3, Part F) are answered here, from what Windows found.
"""

import argparse
import fcntl
import os
import selectors
import socket
import struct
import subprocess
import sys
import time
import uuid

WIFI_REPORT, WIFI_SCANS, WIFI_COMMAND = b"IDWF", b"IDWS", b"IDWC"
SCAN = 1  # the command
PRIMARY, CHARACTERISTIC, CCCD = 0x2800, 0x2803, 0x2902
BASE = bytes.fromhex("00001000800000805f9b34fb")  # a short UUID stands in the first four bytes before it
INVALID_HANDLE, NOT_READABLE, NOT_WRITABLE, INVALID_PDU, UNSUPPORTED, BAD_OFFSET, NOT_FOUND, \
    UNLIKELY, BAD_GROUP = 1, 2, 3, 4, 6, 7, 10, 14, 16
MTU = 23


def say(*what):
    print("radio:", *what, flush=True)


def battery_record(present, percent, charging, plugged):
    """kernel/battery.h's Report, its magic first. A PC without a battery is a full phone on its cable."""
    status = 2 if charging else 5 if plugged and percent >= 99 else 4 if plugged else 3  # BatteryManager's
    current = 1500 if charging else 0 if plugged else -500
    return b"IDBT" + struct.pack("<9i", percent, status, int(bool(plugged)), 1, 300, 3500 + percent * 8, current, -1, -1)


def unhex(s):
    return b"" if s == "-" else bytes.fromhex(s)


# ---- The network --------------------------------------------------------------------------------

def address():
    """This system's address towards the Internet, its mask, gateway and interface; None without one."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("1.1.1.1", 53))  # (sends nothing)
        ip = socket.inet_aton(s.getsockname()[0])
    except OSError:
        return None
    finally:
        s.close()
    mask, gateway, name = b"\xff\xff\xff\0", b"\0\0\0\0", None
    try:
        with open("/proc/net/route") as f:
            routes = [line.split() for line in f][1:]
    except OSError:
        return None
    for r in routes:
        if r[1] == "00000000" and int(r[3], 16) & 2:
            gateway, name = struct.pack("=I", int(r[2], 16)), r[0]
            break
    if name is None:
        return None
    for r in routes:
        to, m = int(r[1], 16), int(r[7], 16)
        if r[0] == name and m not in (0, 0xffffffff) and struct.unpack("=I", ip)[0] & m == to:
            mask = struct.pack("=I", m)
    return ip, mask, gateway, socket.if_nametoindex(name)


class Network:
    """DIR/network-v4, which counts while its publisher holds the lock beside it."""

    def __init__(self, home):
        self.path = os.path.join(home, "network-v4")
        self.lock = open(os.path.join(home, "network-dns.lock"), "a")
        fcntl.lockf(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        self.now = b"none yet"
        self.update()

    def update(self):
        """Whether it changed."""
        a = address()
        new = b""
        if a:
            ip, mask, gateway, index = a
            # default route, Wi-Fi, of a known kind, of a known cost (none)
            new = ip + mask + gateway + struct.pack(">I", 1 | 2 | 4 | 0x20 | index << 8)
        if new == self.now:
            return False
        with open(self.path + ".new", "wb") as f:
            f.write(new)
        os.rename(self.path + ".new", self.path)
        self.now = new
        return True


# ---- ATT ----------------------------------------------------------------------------------------

def short_uuid(u):
    """A UUID as ATT has it: 2 bytes where it is Bluetooth's own, else 16, the last first."""
    if u[4:] == BASE and u[:2] == b"\0\0":
        return u[3:1:-1]
    return u[::-1]


class Attributes:
    """The server's side of ATT for one device, of the services, characteristics and descriptors that
    Windows lists. `ask` sends Windows a command, `send` iOS a PDU. ATT has one request at a time."""

    def __init__(self, ask, send):
        self.ask, self.send = ask, send
        self.table = []  # of handle 1, 2...: (type, value or None, Windows' number)
        self.of = {}  # Windows' number: the handle of its value
        self.properties = {}
        self.group_ends = {}  # handle of a service: its last handle
        self.subscribed = {}  # handle of a CCCD: [the characteristic's number, value]
        self.service = self.pending = self.last_char = None
        self.prepared = []

    def add(self, kind, value, number=None):
        self.table.append((kind, value, number))
        return len(self.table)

    def finish_characteristic(self):
        # (Windows need not list the descriptor by which one asks for notices)
        if self.last_char is not None and self.properties[self.last_char] & 0x30 and not self.has_cccd:
            self.subscribed[self.add(b"\x02\x29", None)] = [self.last_char, b"\0\0"]
            self.group_ends[self.service] = len(self.table)
        self.last_char = None

    def listed(self, words):
        what, number = words[0], int(words[1])
        kind = short_uuid(uuid.UUID(words[-1]).bytes)
        if what == "service":
            self.finish_characteristic()
            self.service = self.add(b"\0\x28", kind)
        elif what == "characteristic":
            self.finish_characteristic()
            self.properties[number] = properties = int(words[2])
            at = self.add(b"\3\x28", None)
            self.table[at - 1] = (b"\3\x28", struct.pack("<BH", properties, at + 1) + kind, None)
            self.of[number] = self.add(kind, None, number)
            self.last_char, self.has_cccd = number, False
        elif kind == b"\x02\x29" and self.last_char is not None:
            self.subscribed[self.add(kind, None)] = [self.last_char, b"\0\0"]
            self.has_cccd = True
        else:
            self.of[number] = self.add(kind, None, number)
        self.group_ends[self.service] = len(self.table)

    def ready(self):
        self.finish_characteristic()

    def error(self, op, handle, why):
        self.send(struct.pack("<BBHB", 1, op, handle, why))

    def local(self, handle):
        if handle in self.subscribed:
            return self.subscribed[handle][1]
        return self.table[handle - 1][1]

    def readable(self, handle):
        number = self.table[handle - 1][2]
        return number not in self.properties or self.properties[number] & 2

    def request(self, pdu):
        op = pdu[0]
        try:
            self.answer(op, pdu)
        except (struct.error, IndexError):
            if not op & 0x40:
                self.error(op, 0, INVALID_PDU)

    def answer(self, op, pdu):
        if op == 0x02:
            self.send(struct.pack("<BH", 3, MTU))
        elif op in (0x04, 0x06, 0x08, 0x10):
            first, last = struct.unpack_from("<HH", pdu, 1)
            if not first or first > last:
                return self.error(op, first, INVALID_HANDLE)
            found = range(first, min(last, len(self.table)) + 1)
            if op == 0x04:
                self.find_information(found, first)
            elif op == 0x06:
                self.find_service(found, first, pdu[5:7], pdu[7:])
            elif op == 0x08:
                self.read_type(found, first, self.wanted(pdu[5:]))
            else:
                self.read_groups(found, first, self.wanted(pdu[5:]))
        elif op in (0x0a, 0x0c):
            handle, = struct.unpack_from("<H", pdu, 1)
            offset = struct.unpack_from("<H", pdu, 3)[0] if op == 0x0c else 0
            self.read(op, handle, offset)
        elif op in (0x12, 0x52, 0x16):
            handle, = struct.unpack_from("<H", pdu, 1)
            if op == 0x16:
                offset, = struct.unpack_from("<H", pdu, 3)
                if not 1 <= handle <= len(self.table) or self.table[handle - 1][2] is None:
                    return self.error(op, handle, NOT_WRITABLE)
                self.prepared.append((handle, offset, pdu[5:]))
                self.send(b"\x17" + pdu[1:])
            else:
                self.write(op, handle, pdu[3:])
        elif op == 0x18:
            parts, self.prepared = self.prepared, []
            if not pdu[1] or not parts:
                return self.send(b"\x19")
            value = b""
            for handle, offset, data in parts:
                if handle != parts[0][0] or offset != len(value):
                    return self.error(op, handle, BAD_OFFSET)
                value += data
            self.write(op, parts[0][0], value)
        elif not op & 0x40 and op != 0x1e:  # neither a command nor a confirmation
            self.error(op, 0, UNSUPPORTED)

    @staticmethod
    def wanted(kind):
        if len(kind) not in (2, 16):
            raise IndexError
        return short_uuid(kind[::-1]) if len(kind) == 16 else kind

    def some(self, reply, entries):
        """As many entries of one size as a PDU holds."""
        size = None
        for e in entries:
            if size not in (None, len(e)) or len(reply) + len(e) > MTU:
                break
            size = len(e)
            reply += e
        self.send(bytes(reply))

    def find_information(self, found, first):
        kinds = [(h, self.table[h - 1][0]) for h in found]
        if not kinds:
            return self.error(0x04, first, NOT_FOUND)
        self.some(bytearray((5, 1 if len(kinds[0][1]) == 2 else 2)), [struct.pack("<H", h) + k for h, k in kinds])

    def find_service(self, found, first, kind, value):
        hits = [struct.pack("<HH", h, self.group_ends[h]) for h in found
                if kind == b"\0\x28" and self.table[h - 1][:2] == (kind, bytes(value))]
        if not hits:
            return self.error(0x06, first, NOT_FOUND)
        self.some(bytearray((7,)), hits)

    def read_groups(self, found, first, kind):
        if kind != b"\0\x28":
            return self.error(0x10, first, BAD_GROUP if kind != b"\1\x28" else NOT_FOUND)
        hits = [struct.pack("<HH", h, self.group_ends[h]) + self.table[h - 1][1] for h in found
                if self.table[h - 1][0] == kind]
        if not hits:
            return self.error(0x10, first, NOT_FOUND)
        self.some(bytearray((0x11, len(hits[0]))), hits)

    def read_type(self, found, first, kind):
        hits = [h for h in found if self.table[h - 1][0] == kind]
        if not hits:
            return self.error(0x08, first, NOT_FOUND)
        if self.local(hits[0]) is None:
            return self.read(0x08, hits[0], 0)
        entries = [struct.pack("<H", h) + self.local(h) for h in hits]
        self.some(bytearray((9, len(entries[0]))), entries)

    def read(self, op, handle, offset):
        if not 1 <= handle <= len(self.table):
            return self.error(op, handle, INVALID_HANDLE)
        if not self.readable(handle):
            return self.error(op, handle, NOT_READABLE)
        value = self.local(handle)
        if value is not None:
            return self.value(op, handle, offset, value)
        number = self.table[handle - 1][2]
        self.pending = (op, handle, offset, number)
        self.ask("read %d" % number)

    def value(self, op, handle, offset, value):
        if offset > len(value):
            self.error(op, handle, BAD_OFFSET)
        elif op == 0x08:
            value = value[:MTU - 4]
            self.send(struct.pack("<BBH", 9, 2 + len(value), handle) + value)
        else:
            self.send(bytes((op + 1,)) + value[offset:offset + MTU - 1])

    def write(self, op, handle, value):
        wants = op != 0x52
        number = self.table[handle - 1][2] if 1 <= handle <= len(self.table) else None
        if handle in self.subscribed:
            state = self.subscribed[handle]
            if len(value) != 2:
                return self.error(op, handle, 13) if wants else None  # invalid length
            state[1] = bytes(value)
            number = state[0]
            how = value[0] & 3
            self.ask("subscribe %d %d" % (number, 1 if how == 3 else how))
        elif number is None:
            return self.error(op, handle, NOT_WRITABLE if 1 <= handle <= len(self.table) else INVALID_HANDLE) \
                if wants else None
        else:
            self.ask("write %d %d %s" % (number, wants, value.hex() or "-"))
        if wants:
            self.pending = (op, handle, 0, number)

    def said(self, words):
        """A line of Windows' about something read, written or changed."""
        what, number = words[0], int(words[1])
        if what == "notify":
            handle = self.of.get(number)
            state = [s[1][0] for s in self.subscribed.values() if s[0] == number]
            if handle and state and state[0] & 3:
                self.send(struct.pack("<BH", 0x1b if state[0] & 1 else 0x1d, handle) + unhex(words[2])[:MTU - 3])
            return
        if not self.pending or self.pending[3] != number or \
                (what == "value") != (self.pending[0] in (0x08, 0x0a, 0x0c)):
            return
        op, handle, offset, _ = self.pending
        self.pending = None
        status = int(words[2])
        if status:
            self.error(op, handle, status)
        elif what == "value":
            self.value(op, handle, offset, unhex(words[3]))
        else:
            self.send(bytes((op + 1,)))


# ---- The two sides ------------------------------------------------------------------------------

class Radio:
    def __init__(self, a):
        self.a = a
        self.select = selectors.DefaultSelector()
        self.network = Network(a.home)
        self.windows = self.wifi = None
        self.wifi_words = "1 1 -48 5180 866 0 02D27A000002 69446F7773".split()  # without Windows
        self.last_report, self.wifi_in, self.connect_at = None, b"", 0
        self.stations, self.scanning = [], False
        self.scanners, self.links = set(), {}
        self.next_link = 0
        self.bluetooth_on = False
        self.lines = b""
        self.battery, self.battery_at = None, 0
        self.battery_words = None if a.windows else (0, 100, 0, 1)

    # Windows
    def start_windows(self):
        if not self.a.windows:
            return
        try:
            self.windows = subprocess.Popen([self.a.windows], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        except OSError as e:
            self.battery_words = (0, 100, 0, 1)
            return say(e)
        os.set_blocking(self.windows.stdout.fileno(), False)
        self.select.register(self.windows.stdout, selectors.EVENT_READ, self.from_windows)

    def ask(self, line):
        if self.windows:
            try:
                self.windows.stdin.write(line.encode() + b"\n")
                self.windows.stdin.flush()
            except OSError:
                pass

    def from_windows(self, pipe):
        data = pipe.read(65536)
        if data is None:
            return
        if not data:
            say("radio.exe ended")
            self.battery_words = self.battery_words or (0, 100, 0, 1)
            self.select.unregister(pipe)
            self.windows = None
            if self.scanning:
                self.send_scans()
            for s in [*self.links, *self.scanners]:
                self.drop(s)
            return
        *lines, self.lines = (self.lines + data).split(b"\n")
        for line in lines:
            words = line.decode("utf-8", "replace").split()
            try:
                self.line(words)
            except (ValueError, IndexError, struct.error) as e:
                say("not understood:", words[:1], e)

    def line(self, words):
        what, rest = words[0], words[1:]
        if what == "wifi":
            self.wifi_words = rest
            say("Wi-Fi:", "on," if rest[0] == "1" else "off,", "connected" if rest[1] == "1" else "not connected")
            self.report()
        elif what == "ap":
            self.stations.append(rest)
        elif what == "scanned":
            self.send_scans()
        elif what == "battery":
            self.battery_words = tuple(map(int, rest[:4]))
            say("battery: %d %%%s" % (self.battery_words[1], ", charging" if self.battery_words[2] else ""))
            self.send_battery()
        elif what == "bluetooth":
            self.bluetooth_on = rest[0] == "1"
            say("Bluetooth:", "on" if self.bluetooth_on else "off")
        elif what == "le":
            record = bytes.fromhex(rest[0]) + struct.pack("BBb", int(rest[1]), int(rest[2]), int(rest[3])) + unhex(rest[4])
            for s in list(self.scanners):
                self.give(s, record)
        elif what == "gatt":
            for s, link in list(self.links.items()):
                if link["name"] == rest[0]:
                    self.from_device(s, link, rest[1:])

    # The battery
    def send_battery(self):
        if not self.a.battery or not self.battery_words:
            return
        try:
            if not self.battery:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.settimeout(1)
                s.connect(self.a.battery)
                self.battery = s
            self.battery.sendall(battery_record(*self.battery_words))
        except OSError:
            self.battery, self.battery_at = None, time.monotonic() + 0.1

    # Wi-Fi
    def connect_wifi(self):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            s.connect(self.a.wifi)
        except OSError:
            return s.close()
        self.wifi, self.last_report, self.wifi_in = s, None, b""
        self.select.register(s, selectors.EVENT_READ, self.from_wifi)
        self.report()

    def close_wifi(self):
        self.select.unregister(self.wifi)
        self.wifi.close()
        self.wifi = None
        self.connect_at = time.monotonic() + 1

    def send_wifi(self, data):
        try:
            self.wifi.sendall(data)
        except OSError:
            self.close_wifi()

    def report(self):
        if not self.wifi:
            return
        powered, up, rssi, mhz, mbps, security = map(int, self.wifi_words[:6])
        bssid, ssid = unhex(self.wifi_words[6]), unhex(self.wifi_words[7])[:32]
        a = address()
        up = up and a is not None
        ip, mask, gateway = a[:3] if up else (b"\0\0\0\0",) * 3
        data = struct.pack("<IIiII4s4s4sI32s6sBxII", powered, bool(up), rssi, mhz, mbps, ip, mask, gateway,
                           len(ssid), ssid, bssid, security, 0, 0)
        if data != self.last_report:
            self.last_report = data
            self.send_wifi(WIFI_REPORT + data)

    def from_wifi(self, s):
        try:
            data = s.recv(4096)
        except OSError:
            data = b""
        if not data:
            return self.close_wifi()
        self.wifi_in += data
        while len(self.wifi_in) >= 16:
            magic, sequence, op, _ = struct.unpack("<4sIII", self.wifi_in[:16])
            self.wifi_in = self.wifi_in[16:]
            if magic != WIFI_COMMAND:
                return self.close_wifi()
            if op == SCAN and not self.scanning:
                self.scanning, self.stations, self.sequence = True, [], sequence
                if self.windows:
                    self.ask("scan %d" % sequence)
                else:
                    self.send_scans()

    def send_scans(self):
        entries = []
        for rssi, mhz, capability, security, bssid, ssid, elements in self.stations[:63]:
            name, more = unhex(ssid)[:32], unhex(elements)
            whole = 0  # elements that fit, none cut
            while whole + 2 <= len(more) and whole + 2 + more[whole + 1] <= 512:
                whole += 2 + more[whole + 1]
            entries.append(self.entry(int(rssi), int(mhz), int(capability), int(security), name, unhex(bssid),
                                      more[:min(whole, len(more))]))
        # The network that iOS is on is always there, also where Windows tells of none
        w = self.wifi_words
        if w[1] == "1" and not any(w[6].lower() == s[4].lower() for s in self.stations):
            # (with the element that tells WPA2's and WPA3's personal kind, else iOS finds its security weak)
            kind = {3: 2, 4: 8}.get(int(w[5]))
            rsn = bytes.fromhex("30140100000fac040100000fac040100000fac%02x0000" % kind) if kind else b""
            entries.append(self.entry(int(w[2]), int(w[3]), 0x11 if rsn else 1, int(w[5]), unhex(w[7])[:32], unhex(w[6]), rsn))
        self.scanning = False
        if self.wifi:
            self.send_wifi(WIFI_SCANS + struct.pack("<II", self.sequence, len(entries)) + b"".join(entries))

    @staticmethod
    def entry(rssi, mhz, capability, security, ssid, bssid, elements):
        return struct.pack("<iIHBB32s6sH512s", rssi, mhz, capability, security, len(ssid), ssid, bssid,
                           len(elements), elements)

    # Bluetooth
    def listen_bluetooth(self):
        path = self.a.bluetooth
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass
        s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        s.bind(path)
        os.chmod(path, 0o600)
        s.listen(16)
        self.select.register(s, selectors.EVENT_READ, self.accept)

    def accept(self, listener):
        s, _ = listener.accept()
        s.setblocking(False)
        # A search for LE devices says nothing: it is one until it says otherwise
        self.scanners.add(s)
        self.select.register(s, selectors.EVENT_READ, self.from_guest)
        self.from_guest(s)
        if s in self.scanners and len(self.scanners) == 1:
            self.ask("le 1")

    def drop(self, s):
        if s in self.scanners:
            self.scanners.discard(s)
            if not self.scanners:
                self.ask("le 0")
        elif s in self.links:
            self.ask("gatt %s close" % self.links.pop(s)["name"])
        self.select.unregister(s)
        s.close()

    def give(self, s, record):
        try:
            s.send(record)
        except BlockingIOError:
            pass  # one advertisement less
        except OSError:
            self.drop(s)

    def answer(self, s, pdu):
        """An ATT PDU: none may be lost."""
        try:
            s.setblocking(True)
            s.settimeout(2)
            s.send(pdu)
            s.setblocking(False)
        except OSError:
            if s in self.links:
                self.drop(s)

    def from_guest(self, s):
        while s.fileno() >= 0:
            try:
                data = s.recv(512)
            except BlockingIOError:
                return
            except OSError:
                data = b""
            if not data:
                return self.drop(s)
            if s in self.links:
                link = self.links[s]
                if link["ready"]:
                    link["att"].request(data)
            elif s in self.scanners and data[:1] == b"G" and len(data) == 8 and self.windows:
                self.scanners.discard(s)
                self.next_link += 1
                name = str(self.next_link)
                self.links[s] = {"name": name, "ready": False, "att": Attributes(
                    lambda line, name=name: self.ask("gatt %s %s" % (name, line)), lambda pdu, s=s: self.answer(s, pdu))}
                self.ask("gatt %s open %s %d" % (name, data[1:7].hex(), data[7]))
            else:
                # A search for classic devices, a phone's visibility, a connection for audio: Windows
                # gives programs no such part of Bluetooth, and a device listed could not be connected
                return self.drop(s)

    def from_device(self, s, link, words):
        if words[0] == "closed":
            self.drop(s)
        elif words[0] == "ready":
            link["att"].ready()
            link["ready"] = True
            self.answer(s, b"Y")
        elif words[0] in ("service", "characteristic", "descriptor"):
            link["att"].listed(words)
        else:
            link["att"].said(words)

    def run(self):
        if self.a.bluetooth:
            self.listen_bluetooth()
        self.start_windows()
        parent_checks = 0
        while True:
            now = time.monotonic()
            if self.a.wifi and not self.wifi and now >= self.connect_at:
                self.connect_wifi()
            if not self.battery and now >= self.battery_at:
                self.send_battery()
            soon = (self.a.wifi and not self.wifi and not self.connect_at) or (self.a.battery and not self.battery)
            for key, _ in self.select.select(0.05 if soon else 2):
                # (one before it may have closed it)
                if key.fileobj.fileno() >= 0:
                    key.data(key.fileobj)
            if now >= parent_checks:
                parent_checks = now + 2
                if self.network.update():
                    self.report()


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--home", required=True)
    p.add_argument("--wifi")
    p.add_argument("--bluetooth")
    p.add_argument("--battery")
    p.add_argument("--windows")
    try:
        Radio(p.parse_args()).run()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    sys.exit(main())
