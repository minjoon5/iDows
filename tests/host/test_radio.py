# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/radio.py between a stand-in for ikernel's sockets and one for windows/radio.cs."""

import os
import socket
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from radio import Attributes, battery_record

BATTERY, LEVEL = "0000180f" + "00001000800000805f9b34fb", "00002a19" + "00001000800000805f9b34fb"
OWN = "6e400001b5a3f393e0a9e50e24dcca9e"
OWN_IN = "6e400002b5a3f393e0a9e50e24dcca9e"
CCCD = "00002902" + "00001000800000805f9b34fb"

WINDOWS = """#!%s
import sys
def out(*lines):
    for line in lines: print(line, flush=True)
out("wifi 1 1 -52 5180 850 3 A1A2A3A4A5A6 686F6D65", "bluetooth 1", "battery 1 73 1 1")
for line in sys.stdin:
    w = line.split()
    if w[0] == "scan":
        out("ap -52 5180 17 3 A1A2A3A4A5A6 686F6D65 0004686F6D65", "ap -70 2437 1 1 B1B2B3B4B5B6 636166C3A9 -", "scanned " + w[1])
    elif w == ["le", "1"]: out("le C0FFEE000001 1 1 -40 020106")
    elif w[0] == "gatt" and w[2] == "open":
        out(*("gatt %%s %%s" %% (w[1], x) for x in ("service 0 %s", "characteristic 1 18 %s", "ready")))
    elif w[0] == "gatt" and w[2] == "read": out("gatt %%s value %%s 0 64" %% (w[1], w[3]))
    elif w[0] == "gatt" and w[2] == "subscribe":
        out("gatt %%s wrote %%s 0" %% (w[1], w[3]), "gatt %%s notify %%s 63" %% (w[1], w[3]))
""" % (sys.executable, BATTERY, LEVEL)


class AttributesTest(unittest.TestCase):
    def setUp(self):
        self.asked, self.sent = [], []
        self.a = Attributes(self.asked.append, self.sent.append)
        for line in ("service 0 " + BATTERY, "characteristic 1 18 " + LEVEL,        # 1; 2, 3, and its CCCD 4
                     "service 2 " + OWN, "characteristic 3 12 " + OWN_IN,            # 5; 6, 7
                     "characteristic 4 32 " + OWN_IN, "descriptor 5 " + CCCD):       # 8, 9, 10
            self.a.listed(line.split())
        self.a.ready()

    def test_battery(self):
        self.assertEqual(struct.unpack("<4s9i", battery_record(1, 40, 0, 0))[:4], (b"IDBT", 40, 3, 0))
        self.assertEqual(struct.unpack("<4s9i", battery_record(0, 100, 0, 1))[:5], (b"IDBT", 100, 5, 1, 1))

    def ask(self, request):
        self.sent.clear()
        self.a.request(bytes.fromhex(request))
        return self.sent[0].hex() if self.sent else None

    def test_discovery(self):
        self.assertEqual(self.ask("020002"), "031700")
        self.assertEqual(self.ask("100100ffff0028"), "1106" + "010004000f18")
        self.assertEqual(self.ask("100500ffff0028"), "1114" + "05000a00" + bytes.fromhex(OWN)[::-1].hex())
        self.assertEqual(self.ask("100b00ffff0028"), "01100b000a")
        self.assertEqual(self.ask("060100ffff00280f18"), "0701000400")
        self.assertEqual(self.ask("08010004000328"), "0907" + "0200120300192a")
        self.assertEqual(self.ask("0803000400" + "0328"), "010803000a")
        self.assertEqual(self.ask("0404000400"), "0501" + "04000229")
        self.assertEqual(self.ask("0400000400"), "0104000001")

    def test_values(self):
        self.assertIsNone(self.ask("0a0300"))
        self.assertEqual(self.asked.pop(), "read 1")
        self.a.said("value 1 0 64".split())
        self.assertEqual(self.sent.pop().hex(), "0b64")
        self.assertEqual(self.ask("0a0700"), "010a070002")  # may only be written
        self.assertIsNone(self.ask("0a0300"))
        self.a.said("value 1 5 -".split())
        self.assertEqual(self.sent.pop().hex(), "010a030005")
        self.assertIsNone(self.ask("0c03001600"))  # what lies behind the first 22 bytes
        self.a.said(["value", "1", "0", "00" * 22 + "aabb"])
        self.assertEqual(self.sent.pop().hex(), "0daabb")
        self.assertIsNone(self.ask("120700beef"))
        self.assertEqual(self.asked.pop(), "write 3 1 beef")
        self.a.said("wrote 3 0".split())
        self.assertEqual(self.sent.pop().hex(), "13")
        self.assertIsNone(self.ask("52070001"))
        self.assertEqual(self.asked.pop(), "write 3 0 01")
        self.assertEqual(self.ask("1607000000aabb"), "1707000000aabb")
        self.assertEqual(self.ask("1607000200cc"), "1707000200cc")
        self.assertIsNone(self.ask("1801"))
        self.assertEqual(self.asked.pop(), "write 3 1 aabbcc")

    def test_notices(self):
        self.a.said("notify 1 63".split())  # not asked for
        self.assertEqual(self.sent, [])
        self.assertIsNone(self.ask("1204000100"))
        self.assertEqual(self.asked.pop(), "subscribe 1 1")
        self.a.said("wrote 1 0".split())
        self.assertEqual(self.sent.pop().hex(), "13")
        self.assertEqual(self.ask("0a0400"), "0b0100")
        self.a.said("notify 1 63".split())
        self.assertEqual(self.sent.pop().hex(), "1b030063")
        self.ask("120a000200")
        self.a.said("wrote 4 0".split())
        self.a.said("notify 4 01".split())
        self.assertEqual(self.sent.pop().hex(), "1d090001")

    def test_malformed(self):
        for request in ("0a", "04", "10010002000028ff", "12", "160100", "200000"):
            self.assertEqual(self.ask(request)[:2], "01", request)
        self.assertIsNone(self.ask("52"))
        self.assertIsNone(self.ask("1e"))


class RadioTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        windows = self.dir / "windows"
        windows.write_text(WINDOWS)
        windows.chmod(0o755)
        listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.addCleanup(listener.close)
        listener.bind(str(self.dir / "wifi"))
        listener.listen()
        listener.settimeout(10)
        p = subprocess.Popen([sys.executable, ROOT / "scripts/radio.py", "--home", tmp.name, "--wifi", self.dir / "wifi",
                              "--bluetooth", self.dir / "blue", "--windows", windows], stdout=subprocess.DEVNULL)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        self.wifi = listener.accept()[0]
        self.wifi.settimeout(10)
        self.addCleanup(self.wifi.close)

    def read(self, n):
        data = b""
        while len(data) < n:
            data += self.wifi.recv(n - len(data)) or self.fail("the link ended")
        return data

    def report(self, ssid):
        while True:
            self.assertEqual(self.read(4), b"IDWF")
            r = struct.unpack("<IIiII4s4s4sI32s6sBxII", self.read(84))
            if r[9][:r[8]] == ssid:
                return r

    def blue(self, first=b""):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.addCleanup(s.close)
        s.settimeout(10)
        s.connect(str(self.dir / "blue"))
        if first:
            s.send(first)
        return s

    def test_wifi(self):
        r = self.report(b"home")
        self.assertEqual((r[0], r[2:5], r[10].hex(), r[11]), (1, (-52, 5180, 850), "a1a2a3a4a5a6", 3))
        route = (self.dir / "network-v4").read_bytes()
        self.assertEqual(route[:12], b"".join(r[5:8]) if r[1] else b"")
        self.wifi.sendall(struct.pack("<4sIII", b"IDWC", 7, 1, 0))
        self.assertEqual(self.read(12), struct.pack("<4sII", b"IDWS", 7, 2))
        first, second = (struct.unpack("<iIHBB32s6sH512s", self.read(564)) for _ in range(2))
        self.assertEqual((first[:5], first[5][:4], first[7], first[8][:6]), ((-52, 5180, 17, 3, 4), b"home", 6, b"\0\4home"))
        self.assertEqual(second[5][:second[4]].decode(), "caf\u00e9")

    def test_bluetooth(self):
        self.report(b"home")  # Windows' side is up
        self.assertEqual(self.blue().recv(100).hex(), "c0ffee000001" "0101d8" "020106")
        self.assertEqual(self.blue(b"I").recv(100), b"")
        self.assertEqual(self.blue(b"V").recv(100), b"")
        device = self.blue(b"G" + bytes.fromhex("c0ffee000001") + b"\1")
        self.assertEqual(device.recv(100), b"Y")
        for request, answer in (("0a0300", "0b64"), ("1204000100", "13")):
            device.send(bytes.fromhex(request))
            self.assertEqual(device.recv(100).hex(), answer)
        self.assertEqual(device.recv(100).hex(), "1b030063")


if __name__ == "__main__":
    unittest.main()
