#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Lightweight interactive web viewer for ikernel's panel link (port 27042)."""

import argparse
import io
import json
import math
import socket
import struct
import threading
import time
from collections import deque
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

from PIL import Image

FRAME, POWER, TOUCH, KEY = 0x42464449, 0x57504449, 0x43544449, 0x594B4449

HTML_PAGE = """<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>iDows</title>
<style>
  * { box-sizing: border-box; user-select: none; -webkit-user-select: none; }
  body {
    margin: 0; background: #111; color: #eee; font-family: system-ui, -apple-system, sans-serif;
    display: flex; flex-direction: column; align-items: center; justify-content: center;
    min-height: 100vh; gap: 12px;
  }
  #stage {
    position: relative; background: #000; border-radius: 28px; overflow: hidden;
    box-shadow: 0 20px 60px rgba(0,0,0,0.7), 0 0 0 2px #333;
    max-height: 86vh; display: flex; align-items: center; justify-content: center;
  }
  #screen {
    display: block; max-height: 86vh; max-width: 92vw; width: auto; height: auto;
  }
  /* Over the picture, so that the browser offers nothing for an image (Edge's buttons on it, a drag). */
  #glass {
    position: absolute; inset: 0; touch-action: none; cursor: default;
    -webkit-tap-highlight-color: transparent; -webkit-touch-callout: none;
  }
  #status {
    position: absolute; inset: 0; display: flex; align-items: center; justify-content: center;
    background: rgba(0,0,0,0.75); font-size: 15px; padding: 24px; text-align: center;
  }
  .bar { display: flex; gap: 8px; flex-wrap: wrap; justify-content: center; }
  button {
    background: #222; color: #eee; border: 1px solid #444; border-radius: 8px;
    padding: 8px 14px; font-size: 13px; cursor: pointer;
  }
  button:hover { background: #333; }
  .meta { font-size: 12px; color: #888; }
  .fps { font-size: 15px; font-variant-numeric: tabular-nums; }
</style>
</head>
<body>
  <div id="stage">
    <img id="screen" src="/stream.mjpg" alt="iOS screen" draggable="false">
    <div id="glass"></div>
    <div id="status">Booting iOS... waiting for backboardd framebuffer</div>
  </div>
  <div class="bar">
    <button onclick="homeSwipe()">Home Swipe</button>
    <button onclick="sendKey('power')">Wake / Power</button>
    <button onclick="sendKey('volup')">Vol +</button>
    <button onclick="sendKey('voldown')">Vol -</button>
    <button onclick="controlCenter()">Control Center</button>
  </div>
  <div class="fps" id="fps">-- fps</div>
  <div class="meta" id="meta">Connecting...</div>
<script>
const img = document.getElementById('screen');
const glass = document.getElementById('glass');
const statusEl = document.getElementById('status');
const metaEl = document.getElementById('meta');
const fpsEl = document.getElementById('fps');
const recent = [];  // the last ten seconds' rates

let down = false;
const sendQueue = [];
let flushing = false;

function coords(e) {
  const r = img.getBoundingClientRect();
  return [
    Math.min(1, Math.max(0, (e.clientX - r.left) / r.width)),
    Math.min(1, Math.max(0, (e.clientY - r.top) / r.height)),
  ];
}

async function flushQueue() {
  if (flushing) return;
  flushing = true;
  try {
    while (sendQueue.length > 0) {
      const item = sendQueue.shift();
      try {
        await fetch(item.path, {
          method: 'POST',
          headers: {'Content-Type': 'application/json'},
          body: JSON.stringify(item.body),
        });
      } catch (_) {}
    }
  } finally {
    flushing = false;
  }
}

function post(path, body) {
  // Coalesce consecutive move events already queued while keeping down/up/cancel strictly ordered.
  if (
    path === '/api/touch' &&
    body.phase === 1 &&
    sendQueue.length > 0 &&
    sendQueue[sendQueue.length - 1].path === '/api/touch' &&
    sendQueue[sendQueue.length - 1].body.phase === 1
  ) {
    sendQueue[sendQueue.length - 1].body = body;
  } else {
    sendQueue.push({path, body});
  }
  flushQueue();
}

glass.addEventListener('pointerdown', (e) => {
  e.preventDefault();
  glass.setPointerCapture(e.pointerId);
  down = true;
  const [x, y] = coords(e);
  post('/api/touch', {phase: 0, x, y});
});
glass.addEventListener('pointermove', (e) => {
  if (!down) return;
  const [x, y] = coords(e);
  post('/api/touch', {phase: 1, x, y});
});
function endPointer(e, phase) {
  if (!down) return;
  down = false;
  const [x, y] = coords(e);
  post('/api/touch', {phase, x, y});
}
glass.addEventListener('pointerup', (e) => endPointer(e, 2));
glass.addEventListener('pointercancel', (e) => endPointer(e, 3));

// Windows draws a grey square under a finger that stays, for the menu it would open.
glass.addEventListener('contextmenu', (e) => e.preventDefault());
glass.addEventListener('touchstart', (e) => e.preventDefault(), {passive: false});

function sendKey(name) { post('/api/key', {name}); }
function homeSwipe() { post('/api/swipe', {x0: 0.5, y0: 0.995, x1: 0.5, y1: 0.4, duration: 0.25}); }
function controlCenter() { post('/api/swipe', {x0: 0.85, y0: 0.0, x1: 0.85, y1: 0.45, duration: 0.25}); }

async function pollStatus() {
  try {
    const r = await fetch('/api/status');
    const s = await r.json();
    if (s.connected && s.frames > 0) {
      statusEl.style.display = 'none';
      recent.push(s.shown_fps);
      if (recent.length > 20) recent.shift();
      fpsEl.textContent = `${s.shown_fps} fps here | iOS draws ${s.ios_fps} fps | best of 10 s: ${Math.max(...recent)}`;
      metaEl.textContent = `Connected | ${s.width}x${s.height} | frame #${s.frames} | panel ${s.power ? 'on' : 'off'}`;
    } else {
      statusEl.style.display = 'flex';
      statusEl.textContent = s.connected
        ? 'Connected to panel link; waiting for first iOS frame...'
        : 'Booting iOS... waiting for backboardd panel link (port 27042)';
      metaEl.textContent = s.connected ? 'Waiting for first frame...' : 'Waiting for backboardd...';
    }
  } catch (e) {
    // The stream does not start again by itself: a page opened anew has one.
    statusEl.style.display = 'flex';
    statusEl.textContent = 'The viewer does not answer. Reload this page once it runs again.';
    metaEl.textContent = 'Not connected';
  }
  setTimeout(pollStatus, 500);
}
pollStatus();
</script>
</body>
</html>
"""

KEY_CODES = {
    "power": (0x0C, 0x30),
    "volup": (0x0C, 0xE9),
    "voldown": (0x0C, 0xEA),
    "home": (0x0C, 0x40),
}


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(min(1 << 20, n - len(buf)))
        if not chunk:
            raise EOFError("panel link closed")
        buf += chunk
    return bytes(buf)


class Rate:
    """How many of something there were in the last second."""

    def __init__(self):
        self.at: deque[tuple[float, int]] = deque()

    def add(self, count: int = 1) -> None:
        self.at.append((time.monotonic(), count))
        self._drop()

    def _drop(self) -> None:
        since = time.monotonic() - 1.0
        while self.at and self.at[0][0] < since:
            self.at.popleft()

    def get(self) -> int:
        self._drop()
        return sum(count for _, count in self.at)


class PanelBridge:
    def __init__(self, host: str, port: int):
        self.host = host
        self.port = port
        self.lock = threading.Lock()
        self.cond = threading.Condition(self.lock)
        self.sock: socket.socket | None = None
        self.send_lock = threading.Lock()
        self.input_lock = threading.Lock()
        self.connected = False
        self.power = True
        self.width = 0
        self.height = 0
        self.frames = 0
        self.jpeg: bytes | None = None
        self.raw: tuple[bytearray, int, int] | None = None  # the newest frame not yet encoded
        self.spare: list[bytearray] = []
        self.changes = 0  # iOS's count of the frames it has shown
        self.ios_rate = Rate()
        self.shown_rate = Rate()

    def start(self) -> None:
        # (two threads: a frame comes in while the one before it is encoded)
        for work in (self._loop, self._encode):
            threading.Thread(target=work, daemon=True).start()

    def _receive(self, s: socket.socket, w: int, h: int, changes: int) -> None:
        size = w * h * 4
        with self.lock:
            buf = self.spare.pop() if self.spare else bytearray()
        if len(buf) != size:
            buf = bytearray(size)
        view = memoryview(buf)
        got = 0
        while got < size:
            n = s.recv_into(view[got:])
            if not n:
                raise EOFError("panel link closed")
            got += n
        with self.cond:
            new = (changes - self.changes) & 0xFFFFFFFF
            self.ios_rate.add(new if self.changes and new < 1000 else 1)
            self.changes = changes
            if self.raw:  # overtaken before it was encoded
                self.spare.append(self.raw[0])
            self.raw = (buf, w, h)
            self.cond.notify_all()

    def _encode(self) -> None:
        while True:
            with self.cond:
                while self.raw is None:
                    self.cond.wait()
                buf, w, h = self.raw
                self.raw = None
            # (the fourth byte goes unused: turning the frame into RGB first took twice as long as
            # all of the rest)
            img = Image.frombuffer("RGBX", (w, h), buf, "raw", "RGBX", 0, 1)
            # Scale down slightly if huge to keep MJPEG responsive
            if w > 720:
                img = img.resize((720, int(h * 720 / w)), Image.Resampling.BILINEAR)
            out = io.BytesIO()
            img.save(out, format="JPEG", quality=82)
            del img
            with self.cond:
                self.width = w
                self.height = h
                self.frames += 1
                self.jpeg = out.getvalue()
                if len(self.spare) < 2:
                    self.spare.append(buf)
                self.cond.notify_all()

    def _loop(self) -> None:
        while True:
            s = None
            try:
                s = socket.create_connection((self.host, self.port), timeout=5.0)
                s.settimeout(None)
                with self.lock:
                    self.sock = s
                    self.connected = True
                while True:
                    magic, a, b, c = struct.unpack("<4I", recv_exact(s, 16))
                    if magic == FRAME:
                        self._receive(s, a, b, c)
                    elif magic == POWER:
                        with self.lock:
                            self.power = bool(a)
            except Exception:
                with self.lock:
                    self.connected = False
                    self.sock = None
                if s is not None:
                    try:
                        s.close()
                    except Exception:
                        pass
                time.sleep(1.0)

    def send_raw(self, data: bytes) -> bool:
        with self.lock:
            s = self.sock
        if s is None:
            return False
        try:
            with self.send_lock:
                s.sendall(data)
            return True
        except Exception:
            return False

    def _send_touch(self, phase: int, x: float, y: float, finger: int = 1) -> bool:
        return self.send_raw(struct.pack("<IIIff", TOUCH, finger, phase, float(x), float(y)))

    def touch(self, phase: int, x: float, y: float, finger: int = 1) -> bool:
        with self.input_lock:
            return self._send_touch(phase, x, y, finger)

    def key(self, name: str) -> bool:
        if name not in KEY_CODES:
            return False
        page, usage = KEY_CODES[name]
        with self.input_lock:
            ok = self.send_raw(struct.pack("<IIIII", KEY, page, usage, 1, 0))
            if not ok:
                return False
            time.sleep(0.06)
            return self.send_raw(struct.pack("<IIIII", KEY, page, usage, 0, 0))

    def swipe(self, x0: float, y0: float, x1: float, y1: float, duration: float = 0.25) -> None:
        duration = max(0.02, min(float(duration), 5.0))
        steps = max(2, int(duration * 60))
        with self.input_lock:
            if not self._send_touch(0, x0, y0):
                return
            for i in range(1, steps + 1):
                t = i / steps
                time.sleep(duration / steps)
                self._send_touch(1, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t)
            self._send_touch(2, x1, y1)


MAX_CONTROL_BODY = 1 << 20


class InvalidContentLength(ValueError):
    pass


class ContentTooLarge(ValueError):
    pass


class InvalidControl(ValueError):
    """A control request whose body names something the panel cannot use."""


def control_number(data: dict, key: str, default, low: float, high: float):
    """The number `key` of a control body, or InvalidControl saying what is wrong with it."""
    value = data.get(key, default)
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise InvalidControl(f"{key} is not a number")
    if not math.isfinite(value) or not low <= value <= high:
        raise InvalidControl(f"{key} is outside {low:g}..{high:g}")
    return value


def parse_content_length(value: str | None) -> int:
    """Length of a JSON control request; reject missing, invalid, negative or huge values."""
    if value is None:
        raise InvalidContentLength("missing Content-Length")
    value = value.strip()
    if not value or not value.isascii() or not value.isdigit():
        raise InvalidContentLength("invalid Content-Length")
    # Bound the digits before int(): Python 3.11+ refuses very long digit strings itself
    # (ValueError, not our error type), and leading zeros count toward that limit. A body
    # over MAX_CONTROL_BODY is rejected whatever the remaining digits are.
    digits = value.lstrip("0") or "0"
    if len(digits) > len(str(MAX_CONTROL_BODY)):
        raise ContentTooLarge("control request body too large")
    length = int(digits)
    if length > MAX_CONTROL_BODY:
        raise ContentTooLarge("control request body too large")
    return length


def _host_matches(url_header: str, host_header: str) -> bool:
    parsed = urlparse(url_header)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        return False
    return parsed.netloc.lower() == host_header.strip().lower()


def _reject_constant(name: str):
    raise InvalidControl(f"{name} is not a number the panel can use")


def make_handler(bridge: PanelBridge):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def _same_origin_ok(self) -> bool:
            host = self.headers.get("Host", "").strip()
            if not host:
                return False
            sec_fetch_site = self.headers.get("Sec-Fetch-Site")
            if sec_fetch_site is not None and sec_fetch_site.strip().lower() != "same-origin":
                return False
            origin = self.headers.get("Origin")
            if origin is not None:
                if origin.strip().lower() == "null" or not _host_matches(origin, host):
                    return False
            else:
                referer = self.headers.get("Referer")
                if referer is not None and not _host_matches(referer, host):
                    return False
            ctype = self.headers.get("Content-Type", "").split(";", 1)[0].strip().lower()
            if ctype != "application/json":
                return False
            return True

        def do_GET(self):
            if self.path in ("/", "/index.html"):
                body = HTML_PAGE.encode("utf-8")
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif self.path == "/api/status":
                with bridge.lock:
                    payload = json.dumps(
                        {
                            "connected": bridge.connected,
                            "power": bridge.power,
                            "width": bridge.width,
                            "height": bridge.height,
                            "frames": bridge.frames,
                            "ios_fps": bridge.ios_rate.get(),
                            "shown_fps": bridge.shown_rate.get(),
                        }
                    ).encode("utf-8")
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)
            elif self.path == "/frame.jpg":
                with bridge.lock:
                    jpg = bridge.jpeg
                if not jpg:
                    self.send_error(HTTPStatus.SERVICE_UNAVAILABLE, "no frame yet")
                    return
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "image/jpeg")
                self.send_header("Content-Length", str(len(jpg)))
                self.end_headers()
                self.wfile.write(jpg)
            elif self.path == "/stream.mjpg":
                self.close_connection = True
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()
                last_seq = -1
                try:
                    while True:
                        with bridge.cond:
                            while bridge.frames == last_seq or bridge.jpeg is None:
                                bridge.cond.wait(timeout=2.0)
                            jpg = bridge.jpeg
                            last_seq = bridge.frames
                        self.wfile.write(
                            b"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: "
                            + str(len(jpg)).encode()
                            + b"\r\n\r\n"
                            + jpg
                            + b"\r\n"
                        )
                        self.wfile.flush()
                        with bridge.lock:
                            bridge.shown_rate.add()
                except Exception:
                    pass
            else:
                self.send_error(HTTPStatus.NOT_FOUND)

        def do_POST(self):
            if not self._same_origin_ok():
                self.send_error(HTTPStatus.FORBIDDEN, "cross-origin or non-JSON control request rejected")
                return
            try:
                n = parse_content_length(self.headers.get("Content-Length"))
            except ContentTooLarge as e:
                self.send_error(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, str(e))
                return
            except InvalidContentLength as e:
                self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                return
            raw = self.rfile.read(n) if n > 0 else b""
            try:
                # NaN and Infinity are not JSON, and the panel cannot use them.
                data = json.loads(raw.decode("utf-8"), parse_constant=_reject_constant)
            except InvalidControl as e:
                self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                return
            except Exception:
                self.send_error(HTTPStatus.BAD_REQUEST, "control body is not JSON")
                return
            if not isinstance(data, dict):
                self.send_error(HTTPStatus.BAD_REQUEST, "control body is not a JSON object")
                return
            try:
                if self.path == "/api/touch":
                    phase = int(control_number(data, "phase", 0, 0, 3))
                    bridge.touch(phase, control_number(data, "x", 0.5, 0.0, 1.0),
                                 control_number(data, "y", 0.5, 0.0, 1.0))
                elif self.path == "/api/key":
                    name = data.get("name", "")
                    if not isinstance(name, str) or name not in KEY_CODES:
                        raise InvalidControl(f"unknown key: {name!r}")
                    bridge.key(name)
                elif self.path == "/api/swipe":
                    bridge.swipe(
                        control_number(data, "x0", 0.5, 0.0, 1.0),
                        control_number(data, "y0", 0.99, 0.0, 1.0),
                        control_number(data, "x1", 0.5, 0.0, 1.0),
                        control_number(data, "y1", 0.4, 0.0, 1.0),
                        control_number(data, "duration", 0.25, 0.0, 60.0),
                    )
                else:
                    self.send_error(HTTPStatus.NOT_FOUND)
                    return
            except InvalidControl as e:
                self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                return
            self.send_response(HTTPStatus.NO_CONTENT)
            self.send_header("Content-Length", "0")
            self.end_headers()

    return Handler


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--panel-host", default="127.0.0.1")
    ap.add_argument("--panel-port", type=int, default=27042)
    ap.add_argument("--listen-host", default="0.0.0.0")
    ap.add_argument("--listen-port", type=int, default=8080)
    args = ap.parse_args()

    bridge = PanelBridge(args.panel_host, args.panel_port)
    bridge.start()
    srv = ThreadingHTTPServer((args.listen_host, args.listen_port), make_handler(bridge))
    print(f"[web-panel] listening on http://{args.listen_host}:{args.listen_port}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
