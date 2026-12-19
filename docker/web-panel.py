#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Lightweight interactive web viewer for ikernel's panel link (port 27042)."""

import argparse
import base64
import binascii
import errno
import io
import json
import os
import plistlib
import re
import secrets
import shutil
import signal
import socket
import stat
import struct
import tempfile
import threading
import time
import zipfile
import zlib
from contextlib import ExitStack, contextmanager
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse
from xml.parsers.expat import ExpatError

FRAME, POWER, TOUCH, KEY = 0x42464449, 0x57504449, 0x43544449, 0x594B4449
PICTURES = 0x504E4449  # which pictures the link sends ('IDNP')

HTML_PAGE = """<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>Carryseed (Docker)</title>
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
    touch-action: none; cursor: pointer;
  }
  #status {
    position: absolute; inset: 0; display: flex; align-items: center; justify-content: center;
    background: rgba(0,0,0,0.75); font-size: 15px; padding: 24px; text-align: center;
  }
  .bar { display: flex; gap: 8px; flex-wrap: wrap; justify-content: center; align-items: center; }
  button, #battery {
    background: #222; color: #eee; border: 1px solid #444; border-radius: 8px;
    padding: 8px 14px; font-size: 13px; cursor: pointer;
  }
  button:hover { background: #333; }
  #battery { display: flex; align-items: center; gap: 8px; padding: 5px 10px; color-scheme: dark; }
  #battery label { display: flex; align-items: center; gap: 4px; }
  #level { width: 100px; }
  #percent { width: 4ch; text-align: right; font-variant-numeric: tabular-nums; }
  .meta { font-size: 12px; color: #888; }
</style>
</head>
<body>
  <div id="stage">
    <img id="screen" src="/stream.mjpg" alt="iOS screen" draggable="false">
    <div id="status">Booting iOS... waiting for backboardd framebuffer</div>
  </div>
  <div class="bar">
    <button onclick="homeSwipe()">Home Swipe</button>
    <button onclick="sendKey('power')">Wake / Power</button>
    <button onclick="sendKey('volup')">Vol +</button>
    <button onclick="sendKey('voldown')">Vol -</button>
    <button onclick="controlCenter()">Control Center</button>
    <div id="battery">
      <label>Battery <input id="level" type="range" min="0" max="100" disabled>
        <output id="percent" for="level">—</output></label>
      <label><input id="charging" type="checkbox" disabled> Charging</label>
      <span id="batteryStatus" role="status"></span>
    </div>
  </div>
  <div class="bar">
    <label>Install IPA <input type="file" id="ipa" accept=".ipa"></label>
    <span id="installStatus" role="status"></span>
  </div>
  <div class="meta" id="meta">Connecting...</div>
<script>
const img = document.getElementById('screen');
const statusEl = document.getElementById('status');
const metaEl = document.getElementById('meta');
const level = document.getElementById('level');
const percent = document.getElementById('percent');
const charging = document.getElementById('charging');
const batteryStatus = document.getElementById('batteryStatus');
let batteryRevision = 0;

const ipa = document.getElementById('ipa');
const installStatus = document.getElementById('installStatus');
ipa.onchange = async () => {
  const file = ipa.files[0];
  if (!file) return;
  ipa.disabled = true;
  try {
    installStatus.textContent = 'Uploading…';
    const response = await fetch('/api/install?name=' + encodeURIComponent(file.name), {
      method: 'POST', headers: {'Content-Type': 'application/octet-stream'}, body: file
    });
    const job = await response.json();
    if (!response.ok) throw new Error(job.error);
    const deadline = Date.now() + 60000;
    do {
      const poll = await fetch('/api/install/' + job.entry);
      const result = await poll.json();
      if (!poll.ok) throw new Error(result.error);
      installStatus.textContent = job.app + ': ' + result.state + (result.detail ? ' — ' + result.detail : '');
      if (result.done) return;
      await new Promise(resolve => setTimeout(resolve, 1000));
    } while (Date.now() < deadline);
    installStatus.textContent += ' (timed out waiting for installer)';
  } catch (error) {
    installStatus.textContent = error.message;
  } finally {
    ipa.disabled = false;
    ipa.value = '';
  }
};

async function batteryRequest(changes) {
  const revision = ++batteryRevision;
  if (changes) level.disabled = charging.disabled = true;
  try {
    const response = await fetch('/api/battery', changes && {
      method: 'POST', headers: {'Content-Type': 'application/json'}, body: JSON.stringify(changes)
    });
    if (!response.ok) throw new Error();
    const state = await response.json();
    if (revision !== batteryRevision || level.matches(':active')) return;
    level.value = state.percent;
    percent.value = state.percent + '%';
    charging.checked = state.charging;
    batteryStatus.textContent = state.connected ? '' : 'Waiting for guest';
  } catch (_) {
    if (revision === batteryRevision) batteryStatus.textContent = changes ? 'Save failed' : 'Unavailable';
  } finally {
    if (revision === batteryRevision) level.disabled = charging.disabled = false;
  }
}
level.oninput = () => { percent.value = level.value + '%'; };
level.onchange = () => batteryRequest({percent: level.valueAsNumber});
charging.onchange = () => batteryRequest({charging: charging.checked});
batteryRequest();
// Pick up changes from Carryseed Settings without interrupting a drag or save.
setInterval(() => {
  if (!document.hidden && !level.disabled && !level.matches(':active')) batteryRequest();
}, 3000);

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

img.addEventListener('pointerdown', (e) => {
  e.preventDefault();
  img.setPointerCapture(e.pointerId);
  down = true;
  const [x, y] = coords(e);
  post('/api/touch', {phase: 0, x, y});
});
img.addEventListener('pointermove', (e) => {
  if (!down) return;
  const [x, y] = coords(e);
  post('/api/touch', {phase: 1, x, y});
});
function endPointer(e) {
  if (!down) return;
  down = false;
  const [x, y] = coords(e);
  post('/api/touch', {phase: 2, x, y});
}
img.addEventListener('pointerup', endPointer);
img.addEventListener('pointercancel', endPointer);

function sendKey(name) { post('/api/key', {name}); }
function homeSwipe() { post('/api/swipe', {x0: 0.5, y0: 0.995, x1: 0.5, y1: 0.4, duration: 0.25}); }
function controlCenter() { post('/api/swipe', {x0: 0.85, y0: 0.0, x1: 0.85, y1: 0.45, duration: 0.25}); }

async function pollStatus() {
  try {
    const r = await fetch('/api/status');
    const s = await r.json();
    if (s.frames > 0) {
      statusEl.style.display = 'none';
      metaEl.textContent = `Connected | ${s.width}x${s.height} | frame #${s.frames} | panel ${s.power ? 'on' : 'off'}`;
    } else {
      statusEl.style.display = 'flex';
      statusEl.textContent = s.connected
        ? 'Connected to panel link; waiting for first iOS frame...'
        : 'Booting iOS... waiting for backboardd panel link (port 27042)';
      metaEl.textContent = s.connected ? 'Waiting for first frame...' : 'Waiting for backboardd...';
    }
  } catch (e) {}
  setTimeout(pollStatus, 1000);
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


def packages_state(data=None):
    """What iOS was started with in Settings > Packages (docker/entrypoint.sh), and ikernel's
    safe mode notice, if SpringBoard is running without tweaks."""
    data = Path(data or os.environ.get("IDROID_DATA", "/data"))
    try:
        state = json.loads((data / "packages.json").read_text())
    except (OSError, ValueError):
        state = {}
    try:
        safe = (data / "root/private/var/idroid/safe-mode.txt").read_text(errors="replace")[:1024]
    except OSError:
        safe = None
    scheme = state.get("scheme")
    return {
        "sileo": bool(state.get("sileo")),
        "tweaks": bool(state.get("tweaks")),
        "roothide": bool(state.get("roothide")),
        "error": state.get("error") or None,
        "installed": bool(state.get("installed")),
        # Which kind is installed: "rootless", "roothide", or None.
        "scheme": scheme if scheme in ("rootless", "roothide") else None,
        "safeMode": safe,
    }

def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(min(1 << 20, n - len(buf)))
        if not chunk:
            raise EOFError("panel link closed")
        buf += chunk
    return bytes(buf)


class Battery:
    def __init__(self, path: Path | None):
        self.path = path
        self.lock = threading.Lock()
        self.sock = None
        self.state = {"percent": 100, "charging": True}
        if path and path.exists():
            try:
                saved = json.loads(path.read_text())
                self.validate(saved)
                self.state.update(saved)
            except (OSError, ValueError) as e:
                print(f"[web-panel] cannot load {path}: {e}", flush=True)
            return

        try:
            percent = int(os.getenv("IDROID_BATTERY_PERCENT", "100"))
            charging = os.getenv("IDROID_BATTERY_CHARGING", "true").strip().lower()
            if charging not in ("true", "false", "1", "0"):
                raise ValueError("invalid IDROID_BATTERY_CHARGING")
            self.update({"percent": percent, "charging": charging in ("true", "1")})
        except (ValueError, OSError) as e:
            print(f"[web-panel] cannot initialize battery: {e}", flush=True)

    @staticmethod
    def validate(data):
        if not isinstance(data, dict) or not data or data.keys() - {"percent", "charging"}:
            raise ValueError("expected percent or charging")
        if "percent" in data and (type(data["percent"]) is not int or not 0 <= data["percent"] <= 100):
            raise ValueError("percent must be an integer from 0 to 100")
        if "charging" in data and type(data["charging"]) is not bool:
            raise ValueError("charging must be a boolean")

    def snapshot(self):
        with self.lock:
            return dict(self.state, connected=self.sock is not None)

    def update(self, changes):
        self.validate(changes)
        with self.lock:
            state = self.state | changes
            if self.path:
                tmp = self.path.with_suffix(".tmp")
                tmp.write_text(json.dumps(state))
                tmp.replace(self.path)
            self.state = state
            if self.sock:
                try:
                    self.sock.sendall(self._record())
                except OSError:
                    self.sock = None  # The watcher will reconnect and replay the latest state.
            return dict(state, connected=self.sock is not None)

    def _record(self):
        # kernel/hostlink.h and BatteryLink.java: Android status, AC bit, tenths
        # of a degree C, mV, signed mA. Let ikernel infer mAh from design capacity.
        percent = self.state["percent"]
        plugged = self.state["charging"]
        status = (5 if percent == 100 else 2) if plugged else 3
        current = {2: 1000, 5: 0, 3: -300}[status]
        return struct.pack("<4s9i", b"IDBT", percent, status, int(plugged), 1,
                           250, 3400 + 8 * percent, current, -1, -1)

    def feed(self, address):
        # ikernel listens and waits only two seconds before starting guest processes, which start
        # once the first record is in: until then, look for it often.
        pause = 0.005
        while True:
            try:
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
                    sock.settimeout(0.25)
                    sock.connect(address)
                    with self.lock:
                        sock.sendall(self._record())
                        self.sock = sock
                    pause = 0.05
                    # ikernel never writes. EOF signals a restart even with no edits.
                    while True:
                        try:
                            if not sock.recv(1):
                                break
                        except TimeoutError:
                            with self.lock:
                                if self.sock is None:
                                    break
            except OSError:
                pass
            finally:
                with self.lock:
                    self.sock = None
            time.sleep(pause)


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
        # The newest picture, as the link sent it: (width, height, RGBA). It becomes a JPEG only when
        # someone asks for one (picture()): nobody looks at most of them, the boot's least of all.
        self.raw: tuple[int, int, bytes] | None = None
        self.encode_lock = threading.Lock()
        self.encoded: tuple[int, bytes] | None = None  # the last JPEG made, and of which frame
        # Whether the link sends the pictures the Mac's GPU shows itself: twelve megabytes each, many a
        # second on a Home Screen whose clock ticks. They come only while someone looks.
        self.viewers = 0
        self.taking = True

    def start(self) -> None:
        t = threading.Thread(target=self._loop, daemon=True)
        t.start()

    def _take(self, on: bool) -> None:
        """Takes the pictures the GPU's host shows, or leaves them (lock held, kernel/hostlink.h's
        'IDNP'). Taken again, the link sends the one on the screen now first."""
        if self.taking == on or self.sock is None:
            return
        self.taking = on
        try:
            with self.send_lock:
                self.sock.sendall(struct.pack("<5I", PICTURES, 0 if on else 1, 0, 0, 0))
        except OSError:
            pass  # the link is gone: _loop sees it too, and a new one starts with every picture

    @contextmanager
    def looking(self):
        """Someone looks at the screen for as long as this is open: the first waits, a second at
        most, for the picture that is there now."""
        with self.cond:
            self.viewers += 1
            if not self.taking and self.raw is not None:
                before = self.frames
                self._take(True)
                self.cond.wait_for(lambda: self.frames != before, timeout=1.0)
        try:
            yield
        finally:
            with self.cond:
                self.viewers -= 1
                if not self.viewers and self.raw is not None:
                    self._take(False)

    def picture(self) -> tuple[int, bytes] | None:
        """The newest picture as a JPEG, with its number; None before the first. Made once a
        picture, however many ask."""
        from PIL import Image

        with self.encode_lock:
            with self.lock:
                number, raw = self.frames, self.raw
            if raw is None:
                return None
            if self.encoded is None or self.encoded[0] != number:
                a, b, rgba = raw
                img = Image.frombytes("RGBA", (a, b), rgba).convert("RGB")
                # Scale down slightly if huge to keep MJPEG responsive
                if a > 720:
                    img = img.resize((720, int(b * 720 / a)), Image.Resampling.BILINEAR)
                out = io.BytesIO()
                img.save(out, format="JPEG", quality=82)
                self.encoded = (number, out.getvalue())
            return self.encoded

    def _loop(self) -> None:
        while True:
            s = None
            try:
                s = socket.create_connection((self.host, self.port), timeout=5.0)
                s.settimeout(None)
                with self.encode_lock, self.lock:
                    self.sock = s
                    self.frames = 0
                    self.raw = self.encoded = None
                    self.taking = True
                    self.connected = True
                while True:
                    magic, a, b, c = struct.unpack("<4I", recv_exact(s, 16))
                    if magic == FRAME:
                        rgba = recv_exact(s, a * b * 4)
                        with self.cond:
                            self.width = a
                            self.height = b
                            self.frames += 1
                            self.raw = (a, b, rgba)
                            if not self.viewers:
                                self._take(False)
                            self.cond.notify_all()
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


DATA = Path("/data")
MAX_UPLOAD = 4 * 1024**3


class EncryptedIPA(ValueError):
    """The guest cannot launch App Store-encrypted code."""

    def __init__(self, path=None):
        message = ("This app is encrypted by the App Store and cannot run in Carryseed. "
                   "Install an unencrypted (decrypted or self-built) .ipa.")
        super().__init__(message if path is None else f"{message} Encrypted: {path}")


def _read_fields(f, offset, end, fmt):
    """Keep each fixed-size read inside its file, slice or load command."""
    size = struct.calcsize(fmt)
    if offset < 0 or offset + size > end:
        raise struct.error("Truncated Mach-O")
    f.seek(offset)
    return struct.unpack(fmt, f.read(size))


def _encrypted_slice(f, start, end):
    """Read only the public Mach-O header and load command fields needed for cryptid."""
    magic, = _read_fields(f, start, end, "<I")
    header_size = {0xFEEDFACE: 28, 0xFEEDFACF: 32}.get(magic)
    if not header_size:
        return False
    count, size = _read_fields(f, start + 16, end, "<II")
    pos = start + header_size
    commands_end = pos + size
    if commands_end > end or count > size // 8:
        return False
    for _ in range(count):
        cmd, length = _read_fields(f, pos, commands_end, "<II")
        if length < 8 or pos + length > commands_end:
            return False
        # LC_ENCRYPTION_INFO and LC_ENCRYPTION_INFO_64 share the cryptid offset.
        if cmd in (0x21, 0x2C):
            cryptid, = _read_fields(f, pos + 16, pos + length, "<I")
            if cryptid:
                return True
        pos += length
    return False


def _macho_slices(f, end):
    """Yield file ranges without allocating a table based on an untrusted count."""
    magic, = _read_fields(f, 0, end, ">I")
    # Universal binaries use big-endian fat_arch or fat_arch_64 records.
    fmt = {0xCAFEBABE: ">8xII4x", 0xCAFEBABF: ">8xQQ8x"}.get(magic)
    if fmt is None:
        yield 0, end
        return
    count, = _read_fields(f, 4, end, ">I")
    stride = struct.calcsize(fmt)
    table_end = 8 + count * stride
    if table_end > end:
        return
    for pos in range(8, table_end, stride):
        start, size = _read_fields(f, pos, end, fmt)
        if table_end <= start and start + size <= end:
            yield start, start + size


def _encrypted_macho(path):
    """Check every architecture. Leave unrelated files and malformed binaries to the guest."""
    if not path.is_file():
        return False
    with path.open("rb") as f:
        end = os.fstat(f.fileno()).st_size
        if end < 8:  # Too short for even a fat header.
            return False
        for start, limit in _macho_slices(f, end):
            try:
                if _encrypted_slice(f, start, limit):
                    return True
            except struct.error:
                continue  # A truncated slice says nothing about the next architecture.
    return False


def _check_encryption(app, executable):
    # CFBundleExecutable is an untrusted filename, never a path outside the bundle.
    if (not isinstance(executable, str) or executable in ("", ".", "..")
            or "/" in executable or "\0" in executable):
        executable = app.stem
    if _encrypted_macho(app / executable):
        raise EncryptedIPA()
    for folder in ("Frameworks", "PlugIns"):
        for path in (app / folder).rglob("*"):
            if _encrypted_macho(path):
                raise EncryptedIPA(path.relative_to(app))


def extract_ipa(source, out: Path):
    """Extract into an empty staging directory. Never write through archive links."""
    links = []
    with zipfile.ZipFile(source) as archive:
        for info in archive.infolist():
            # Some archivers (zip -r x.ipa ./Payload) spell the members ./Payload/...: the same
            # payload. The checks below see the name without it.
            name = re.sub(r"^(?:\./)+", "", info.filename)
            if not name.startswith("Payload/"):
                continue
            parts = Path(name).parts
            if ".." in parts or "\0" in info.orig_filename:
                raise ValueError("Unsafe IPA path")
            if any(p.startswith("._") or p == "__MACOSX" for p in parts):
                continue
            dest = out.joinpath(*parts)
            mode = info.external_attr >> 16
            if stat.S_ISLNK(mode):
                if len(parts) > 2 and parts[1].endswith(".app") and info.file_size <= 4096:
                    target = os.fsdecode(archive.read(info))
                    if target and "\0" not in target and not os.path.isabs(target):
                        links.append((dest, target))
            elif info.is_dir():
                dest.mkdir(parents=True, exist_ok=True)
            else:
                dest.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(info) as src, dest.open("xb") as dst:
                    shutil.copyfileobj(src, dst, 1024 * 1024)
                if mode & 0o777:
                    dest.chmod(mode & 0o777)

    apps = list((out / "Payload").glob("*.app"))
    if len(apps) != 1 or not apps[0].is_dir():
        raise ValueError("Expected exactly one Payload/*.app directory")
    app = apps[0]
    for dest, _ in links:
        dest.parent.mkdir(parents=True, exist_ok=True)
    for dest, target in links:
        dest.symlink_to(target)
    # Check the complete link graph, including forward references and cycles.
    root = app.resolve()
    for dest, _ in links:
        try:
            if dest.resolve(strict=True).is_relative_to(root):
                continue
        except (OSError, RuntimeError):
            pass
        dest.unlink()

    bundle = executable = None
    try:
        with (app / "Info.plist").open("rb") as f:
            metadata = plistlib.load(f)
        if isinstance(metadata, dict):
            executable = metadata.get("CFBundleExecutable")
            if isinstance(metadata.get("CFBundleIdentifier"), str):
                bundle = metadata["CFBundleIdentifier"]
    except (OSError, ValueError, plistlib.InvalidFileException, ExpatError):
        pass  # The guest validates the bundle and reports any installation error.
    _check_encryption(app, executable)
    return app.name, bundle


ZONE_NAME = re.compile(r"[A-Za-z0-9_+-]+(?:/[A-Za-z0-9_+-]+)*")


def set_time_zone(zone, root=None, saved=None):
    """Point the guest's zone links at zone, as iOS Settings does (/var/db/timezone/localtime,
    a link into /var/db/timezone/zoneinfo), and keep the choice in saved for the next boot
    (docker/entrypoint.sh). Returns whether the links changed. The Android app does the same
    at every boot (app/.../GuestFiles.java timeZone)."""
    root = root or DATA / "root"
    saved = saved or DATA / "timezone"
    if not isinstance(zone, str) or len(zone) > 64 or not ZONE_NAME.fullmatch(zone) or ".." in zone:
        raise ValueError("bad time zone name")
    if not (root / "usr/share/zoneinfo.default" / zone).is_file():
        raise ValueError("the firmware has no zone " + zone)
    target = "/var/db/timezone/zoneinfo/" + zone
    changed = False
    for link in (root / "private/var/db/timezone/localtime", root / "private/etc/localtime"):
        if link.parent.is_dir() and not (link.is_symlink() and os.readlink(link) == target):
            fresh = link.with_name(link.name + ".new")
            fresh.unlink(missing_ok=True)
            fresh.symlink_to(target)
            fresh.replace(link)
            changed = True
    tmp = saved.with_name(saved.name + ".new")
    tmp.write_text(zone + "\n")
    tmp.replace(saved)
    return changed


@contextmanager
def _app_dir(*parts, parent=None):
    # Keep each directory pinned while inspecting its children, even during an install.
    with ExitStack() as stack:
        for part in parts:
            parent = os.open(part, os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
            stack.callback(os.close, parent)
        yield parent


def _plist_at(directory, rel):
    """The plist at rel below the open directory (None if it is none), no link followed."""
    try:
        *dirs, name = rel.split("/")
        with _app_dir(*dirs, parent=directory) as parent:
            fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=parent)
            with os.fdopen(fd, "rb") as f:
                st = os.fstat(fd)
                if not stat.S_ISREG(st.st_mode) or st.st_size > 1024 * 1024:
                    return None
                info = plistlib.loads(f.read(1024 * 1024))
    except Exception:
        return None
    return info if isinstance(info, dict) else None


def _container_app(container, placeholders=frozenset()):
    """The app in a bundle container: (the installed app, None), or (None, the app of iOS's own)
    for a removable system app, which fwprep stages into a container as iOS's own migrator
    would (tools/fwprep/data.go stageSystemApps): one of Apple's whose name the firmware has a
    placeholder for. (None, None) where there is no one app, or none the Home Screen shows."""
    with os.scandir(container) as entries:
        apps = [e.name for e in entries if e.name.endswith(".app") and e.is_dir(follow_symlinks=False)]
    if len(apps) != 1:
        return None, None
    with _app_dir(apps[0], parent=container) as app:
        info = _plist_at(app, "Info.plist")
        if info is None:
            return None, None

        def string(key):
            value = info.get(key)
            return value if isinstance(value, str) else ""

        bundle = string("CFBundleIdentifier")
        if not bundle:
            return None, None
        if apps[0] in placeholders and bundle.startswith("com.apple."):
            return None, _system_app(lambda rel: _plist_at(app, rel), Path(apps[0]).stem)
    name = string("CFBundleDisplayName") or string("CFBundleName") or Path(apps[0]).stem
    return dict(bundle=bundle, name=name, version=string("CFBundleShortVersionString"),
                build=string("CFBundleVersion")), None


def _container_apps(root=None):
    """The apps in the bundle containers: the installed ones, and iOS's own removable ones."""
    root = Path(root or DATA / "root")
    base = (root, "private", "var", "containers", "Bundle", "Application")
    try:
        placeholders = frozenset(os.listdir(root / "System/Library/AppPlaceholders"))
    except OSError:
        placeholders = frozenset()
    installed, system = [], []
    try:
        with _app_dir(*base) as directory, os.scandir(directory) as entries:
            for entry in entries:
                try:
                    if not entry.is_dir(follow_symlinks=False):
                        continue
                    with _app_dir(entry.name, parent=directory) as container:
                        app, own = _container_app(container, placeholders)
                    if app:
                        installed.append(app)
                    if own:
                        system.append(own)
                except Exception:
                    # A malformed plist or disappearing container must not hide other apps.
                    continue
    except OSError:
        return [], []
    return installed, system


def installed_apps(root=None):
    """Only user bundle containers are eligible for uninstall: not the removable system apps
    in containers of their own, which are deleted from the Home Screen as on a phone (installd
    then records that they are gone)."""
    return sorted(_container_apps(root)[0], key=lambda app: app["name"].casefold())


TWEAK_APPS = Path("private/var/idroid/tweak-apps.txt")


def _plist(path):
    try:
        with open(path, "rb") as f:
            info = plistlib.loads(f.read(1024 * 1024))
    except Exception:
        return None
    return info if isinstance(info, dict) else None


def _system_app(read, stem):
    """An app of iOS's own (read gives the plists of its bundle, its Info.plist first; None for
    one the Home Screen does not show: tagged hidden, one that may not be launched (the hosts
    of Messages' and Business Chat's extensions), or one whose icon is off unless a preference
    turns it on (Xcode Previews, Sidecar))."""
    info = read("Info.plist")
    if not info:
        return None
    bundle, exe = info.get("CFBundleIdentifier"), info.get("CFBundleExecutable")
    tags = info.get("SBAppTags")
    if not isinstance(bundle, str) or not isinstance(exe, str) or (isinstance(tags, list) and "hidden" in tags):
        return None
    if info.get("LSApplicationLaunchProhibited") is True or info.get("SBIconVisibilityDefaultVisible") is False:
        return None
    name = None
    # The Home Screen's English name: InfoPlist.loctable (every language in one file, keyed by
    # language) in newer apps (Translate, Voice Memos, Find My), else en.lproj's strings.
    table = read("InfoPlist.loctable") or {}
    tables = [table.get("en")] if isinstance(table, dict) else []
    tables += [read(lproj + "/InfoPlist.strings") for lproj in ("en.lproj", "Base.lproj")]
    for strings in tables:
        if not isinstance(strings, dict):
            continue
        name = strings.get("CFBundleDisplayName") or strings.get("CFBundleName")
        if isinstance(name, str) and name:
            break
    if not isinstance(name, str) or not name:
        name = info.get("CFBundleDisplayName") or info.get("CFBundleName") or stem
    return dict(bundle=bundle, name=str(name))


def picked_tweak_apps(data=None):
    try:
        text = (Path(data or DATA) / "root" / TWEAK_APPS).read_text(errors="replace")
    except OSError:
        return []
    return sorted({line.strip() for line in text.splitlines() if line.strip()})


def tweak_apps(data=None):
    """The apps roothide's tweaks may go into: the Home Screen (SpringBoard), iOS's own apps and
    the installed ones, each with whether it is picked (ikernel injects into those)."""
    data = Path(data or DATA)
    root = data / "root"
    picked = set(picked_tweak_apps(data))
    apps = [dict(bundle="com.apple.springboard", name="Home Screen", kind="system")]
    system = []
    try:
        candidates = sorted((root / "Applications").glob("*.app"))
    except OSError:
        candidates = []
    # iOS's own apps: the built-in ones in /Applications, and the removable ones, each in a
    # bundle container (in /Applications too on a root no fwprep has moved them out of yet).
    installed, removable = _container_apps(root)
    seen = {"com.apple.springboard"}
    for info in [_system_app(lambda rel, app=app: _plist(app / rel), app.stem) for app in candidates] + removable:
        if info and info["bundle"] not in seen:
            seen.add(info["bundle"])
            system.append(dict(info, kind="system"))
    apps += sorted(system, key=lambda a: a["name"].casefold())
    apps += [dict(bundle=a["bundle"], name=a["name"], kind="installed")
             for a in sorted(installed, key=lambda a: a["name"].casefold())]
    for a in apps:
        a["picked"] = a["bundle"] in picked
    return {"apps": apps, "picked": sorted(picked)}


def set_tweak_apps(bundles, data=None):
    """Saves the apps roothide's tweaks go into; an app picks it up when it next starts."""
    if not isinstance(bundles, list) or len(bundles) > 1000:
        raise ValueError("expected a list of bundle identifiers")
    for b in bundles:
        _validate_bundle(b)
    path = Path(data or DATA) / "root" / TWEAK_APPS
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".new")
    tmp.write_text("".join(b + "\n" for b in sorted(set(bundles))))
    os.replace(tmp, path)
    return picked_tweak_apps(data)


def _validate_bundle(bundle):
    if not isinstance(bundle, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.-]{0,199}", bundle):
        raise ValueError("expected a bundle identifier")


def _send_app_command(line, fifo):
    try:
        fd = os.open(fifo or DATA / "open-app.fifo", os.O_WRONLY | os.O_NONBLOCK)
    except OSError:
        return False
    try:
        os.write(fd, line)
        return True
    except OSError:
        return False
    finally:
        os.close(fd)


def open_app(bundle, fifo=None):
    """Ask the running guest (idroid-installd) to open the app with this bundle identifier.
    False when nothing reads the FIFO (iOS is not up yet)."""
    _validate_bundle(bundle)
    return _send_app_command(bundle.encode() + b"\n", fifo)


def _ask_installd(command, answer, fifo=None, data=None, wait=3.0):
    """Sends idroid-installd a command and returns what it then leaves in the file answer
    (in the root's /private/var/idroid), or None when iOS is not up or does not answer."""
    result = Path(data or DATA) / "root/private/var/idroid" / answer
    try:
        result.unlink()
    except OSError:
        pass
    if not _send_app_command(command, fifo):
        return None
    deadline = time.monotonic() + wait
    while time.monotonic() < deadline:
        try:
            return result.read_text(errors="replace").strip()
        except OSError:
            time.sleep(0.02)
    return None


def front_app(fifo=None, data=None, wait=2.0):
    """The bundle identifier of the app in front; "" on the Home or Lock Screen, None where it
    is not known (iOS not up yet)."""
    return _ask_installd(b"-front\n", "front-app", fifo, data, wait)


def paste_text(text, fifo=None, data=None, wait=3.0):
    """Has idroid-installd put text on iOS's pasteboard (for the host to paste with Command-V).
    Returns its answer: "ok", or why not."""
    if not isinstance(text, str) or not text or len(text.encode()) > 65536:
        raise ValueError("text must be 1 to 65536 bytes")
    folder = Path(data or DATA) / "root/private/var/idroid"
    fd = os.open(folder / "paste-text", os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write(text)
    answer = _ask_installd(b"-paste\n", "paste-result", fifo, data, wait)
    return "iOS does not answer" if answer is None else answer


PASTE_IMAGE_LIMIT = 16 * 1024 * 1024


def paste_image(png, fifo=None, data=None, wait=5.0):
    """Has idroid-installd put a PNG picture on iOS's pasteboard, as paste_text does text.
    Returns its answer: "ok", or why not."""
    if not isinstance(png, bytes) or not png.startswith(b"\x89PNG\r\n\x1a\n") or len(png) > PASTE_IMAGE_LIMIT:
        raise ValueError("image must be a PNG of at most 16 MiB")
    folder = Path(data or DATA) / "root/private/var/idroid"
    fd = os.open(folder / "paste-image", os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(png)
    answer = _ask_installd(b"-paste-image\n", "paste-result", fifo, data, wait)
    return "iOS does not answer" if answer is None else answer


def restart_springboard(fifo=None):
    """Ask idroid-installd to restart SpringBoard (Device > Restart SpringBoard), as Sileo's
    sbreload does. False when iOS is not up."""
    return _send_app_command(b"-respring\n", fifo)


# ---- Development (carryseed push, pull, exec, kill, tweak): off unless the device was started
# with it on (Settings > Agents > Develop on the Mac: "develop" in IDROID_PACKAGES). It lets
# whoever reaches this panel run anything inside this iOS, as root.

DEVELOP_FILE_LIMIT = 256 * 1024 * 1024
DEVELOP_OUTPUT_LIMIT = 1024 * 1024
_run_lock = threading.Lock()


def develop_enabled():
    return "develop" in os.environ.get("IDROID_PACKAGES", "").split(",")


def guest_path(path, root=None, create_parents=False, owner=None):
    """The file in this VM that iOS's absolute path names: under the root, with iOS's own
    links followed inside it (an absolute link's target is iOS's, not the VM's). The last
    component is not followed. Raises ValueError for a path that is not iOS's to name."""
    root = Path(root or DATA / "root")
    if not isinstance(path, str) or not path.startswith("/") or "\0" in path or len(path) > 1024:
        raise ValueError("path must be an absolute path in iOS")
    parts = [p for p in path.split("/") if p and p != "."]
    if not parts or ".." in parts:
        raise ValueError("path must name a file, without ..")
    here, links = root, 0
    pending = parts[:-1]
    while pending:
        name = pending.pop(0)
        if name in ("", "."):
            continue
        if name == "..":
            here = here.parent if here != root else root
            continue
        step = here / name
        if step.is_symlink():
            links += 1
            if links > 40:
                raise ValueError("too many links in the path")
            target = os.readlink(step)
            if target.startswith("/"):
                here = root
            pending = [p for p in target.split("/") if p] + pending
            continue
        if not step.exists():
            if not create_parents:
                raise ValueError("no such folder: " + "/" + "/".join(step.relative_to(root).parts))
            step.mkdir(mode=0o755)
            if owner is not None:
                os.chown(step, owner, owner)
        elif not step.is_dir():
            raise ValueError("not a folder: " + name)
        here = step
    return here / parts[-1]


def _owner_id(owner):
    if owner in (None, "root"):
        return 0
    if owner == "mobile":
        return 501
    raise ValueError('owner must be "root" or "mobile"')


def push_file(path, content, mode=0o644, owner=None, root=None):
    """Writes a file into iOS. Returns its size."""
    if not isinstance(content, bytes) or len(content) > DEVELOP_FILE_LIMIT:
        raise ValueError("the file is too large")
    if not isinstance(mode, int) or mode & ~0o7777:
        raise ValueError("mode must be permission bits")
    uid = _owner_id(owner)
    target = guest_path(path, root, create_parents=True, owner=uid)
    if target.is_symlink() or target.is_dir():
        raise ValueError("the path names a link or a folder")
    fd, temp = tempfile.mkstemp(prefix=".push-", dir=target.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(content)
        os.chmod(temp, mode)
        os.chown(temp, uid, uid)
        os.replace(temp, target)
    except BaseException:
        try:
            os.unlink(temp)
        except OSError:
            pass
        raise
    return len(content)


def pull_file(path, root=None):
    target = guest_path(path, root)
    if target.is_symlink():
        target = guest_path(os.path.join(os.path.dirname(path), os.readlink(target)), root)
    if not target.is_file():
        raise ValueError("no such file")
    if target.stat().st_size > DEVELOP_FILE_LIMIT:
        raise ValueError("the file is too large")
    return target.read_bytes()


def run_command(argv, user="root", timeout=60, cwd=None, fifo=None, data=None):
    """Runs a program inside iOS through idroid-installd ("-run"). Returns its result
    ("exit N", "signal N", "timeout", "error WHY"; None: iOS does not answer), its exit code
    when it has one, and its output (both streams, the last megabyte)."""
    if (not isinstance(argv, list) or not argv or len(argv) > 255
            or not all(isinstance(a, str) and "\0" not in a for a in argv)):
        raise ValueError("argv must be a list of strings")
    if not argv[0].startswith("/"):
        raise ValueError("the program needs its full path")
    # A program of the packages named under /var/jb (the Mac's `exec sh=` asks for
    # /var/jb/usr/bin/sh) is in roothide's jbroot where the packages are roothide.
    if argv[0].startswith("/var/jb/"):
        prefix = _jb_prefix(data)
        if prefix and prefix != "/var/jb":
            argv = [prefix + argv[0][len("/var/jb"):]] + argv[1:]
    if user not in ("root", "mobile"):
        raise ValueError('user must be "root" or "mobile"')
    if not isinstance(timeout, (int, float)) or isinstance(timeout, bool) or not 1 <= timeout <= 1800:
        raise ValueError("timeout must be 1 to 1800 seconds")
    request = {"argv": argv, "user": user, "timeout": timeout}
    if cwd is not None:
        if not isinstance(cwd, str) or not cwd.startswith("/"):
            raise ValueError("cwd must be an absolute path")
        request["cwd"] = cwd
    folder = Path(data or DATA) / "root/private/var/idroid"
    with _run_lock:
        for name in ("run-output", "run-request"):
            try:
                (folder / name).unlink()
            except OSError:
                pass
        fd = os.open(folder / "run-request", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            json.dump(request, f)
        os.chown(folder / "run-request", 0, 0)
        result = _ask_installd(b"-run\n", "run-result", fifo, data, timeout + 10)
        output = b""
        try:
            with open(folder / "run-output", "rb") as f:
                size = f.seek(0, os.SEEK_END)
                f.seek(max(0, size - DEVELOP_OUTPUT_LIMIT))
                output = f.read()
        except OSError:
            pass
    code = None
    if result and result.startswith("exit "):
        try:
            code = int(result[5:])
        except ValueError:
            pass
    return {"result": result, "code": code, "output": output.decode("utf-8", "replace")}


def kill_app(bundle, fifo=None, data=None):
    """Ends an app's processes. Returns idroid-installd's answer: "ended N", "not installed"."""
    _validate_bundle(bundle)
    return _ask_installd(b"-kill " + bundle.encode() + b"\n", "kill-result", fifo, data, 5.0)


def _jb_prefix(data=None):
    """Where the packages are, as iOS names it: /var/jb, or roothide's jbroot. None: no packages."""
    state = packages_state(data)
    if not state.get("installed"):
        return None
    if state.get("scheme") == "roothide":
        base = Path(data or DATA) / "root/private/var/containers/Bundle/Application"
        for entry in sorted(base.glob(".jbroot-*")):
            return "/var/containers/Bundle/Application/" + entry.name
        return None
    return "/var/jb"


_TWEAK_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9._+-]{0,63}\Z")
SPRINGBOARD = "com.apple.springboard"


def _filter_bundles(plist):
    """The bundle identifiers a tweak's filter names (Filter > Bundles)."""
    try:
        bundles = plistlib.loads(plist).get("Filter", {}).get("Bundles", [])
    except Exception:
        # The old text form, which Theos projects are written in and plistlib does not read:
        # { Filter = { Bundles = ( "com.apple.springboard", com.apple.Preferences ); }; }
        found = re.search(rb"\bBundles\s*=\s*\(([^)]*)\)", plist)
        if not found or not re.search(rb"\bFilter\s*=", plist):
            raise ValueError("the filter is not a property list") from None
        bundles = [b.decode("utf-8", "replace").strip().strip('"')
                   for b in re.split(rb"[,\s]+", found.group(1).strip()) if b.strip().strip(b'"')]
    if not isinstance(bundles, list) or not all(isinstance(b, str) for b in bundles):
        raise ValueError("the filter's Bundles must be a list of bundle identifiers")
    return bundles


def reload_bundles(bundles, fifo=None, data=None):
    """Restarts what a tweak goes into, so that it is loaded (or gone): SpringBoard starts
    again; an app is ended, to be opened again. Returns what was done, per bundle."""
    done = {}
    for bundle in dict.fromkeys(bundles):
        if bundle == SPRINGBOARD:
            done[bundle] = "restarted" if restart_springboard(fifo) else "iOS does not answer"
            continue
        try:
            done[bundle] = kill_app(bundle, fifo, data) or "iOS does not answer"
        except ValueError:
            done[bundle] = "not a bundle identifier"
    return done


def guest_processes(name, proc="/proc"):
    """The VM's process ids of the iOS processes running a program of this name (ikernel names
    each one's first thread after its program, cut to 15 characters as Linux does)."""
    found = []
    try:
        entries = os.listdir(proc)
    except OSError:
        return found
    for entry in entries:
        if entry.isdigit():
            try:
                if Path(proc, entry, "comm").read_text().strip() == name[:15]:
                    found.append(int(entry))
            except OSError:
                pass
    return sorted(found)


def process_maps(pid, text, proc="/proc"):
    """Whether a file whose path contains `text` is mapped in the process."""
    try:
        return text in Path(proc, str(pid), "maps").read_text(errors="replace")
    except OSError:
        return False


def tweaks_loaded(names, folder_name="/TweakInject/", proc="/proc"):
    """For each tweak name, the programs it is loaded in now (read from the VM's process
    table: an iOS process is a process here, and a loaded dylib a mapped file)."""
    loaded = {name: [] for name in names}
    if not loaded:
        return loaded
    try:
        entries = [e for e in os.listdir(proc) if e.isdigit()]
    except OSError:
        return loaded
    for entry in entries:
        try:
            maps = Path(proc, entry, "maps").read_text(errors="replace")
        except OSError:
            continue
        if folder_name not in maps:
            continue
        try:
            program = Path(proc, entry, "comm").read_text().strip()
        except OSError:
            continue
        for name in names:
            if f"{folder_name}{name}.dylib" in maps and program not in loaded[name]:
                loaded[name].append(program)
    return loaded


LOG_LIMIT = 8 * 1024 * 1024   # a log longer than this is cut to its last LOG_KEEP bytes
LOG_KEEP = 1024 * 1024
CRASH_REPORT_LIMIT = 4 * 1024 * 1024  # of one crash report: more is not read


def log_folder(root=None):
    return Path(root or DATA / "root") / "private/var/idroid/logs"


def read_log(bundle, lines=200, match=None, previous=False, root=None):
    """What an app (or SpringBoard) printed since it started: stderr, stdout and NSLog (not os_log alone),
    which ikernel keeps on a device started for development. previous: the run before, which
    is where a crash's last words are. Returns the last `lines` lines (of those containing
    `match`, if given)."""
    _validate_bundle(bundle)
    lines = max(1, min(int(lines), 5000))
    file = log_folder(root) / (bundle + (".previous.log" if previous else ".log"))
    try:
        size = file.stat().st_size
        with open(file, "rb") as f:
            f.seek(max(0, size - 4 * 1024 * 1024))
            text = f.read().decode("utf-8", "replace")
    except OSError:
        return {"bundle": bundle, "lines": [], "started": False}
    kept = text.splitlines()
    if size > 4 * 1024 * 1024:
        kept = kept[1:]
    if match:
        kept = [line for line in kept if match in line]
    return {"bundle": bundle, "lines": kept[-lines:], "started": True, "size": size}


def crash_folder(root=None):
    return Path(root or DATA / "root") / "private/var/mobile/Library/Logs/CrashReporter"


def _crash_parts(text):
    """A crash report (.ips) is two JSON values: a header on its first line, then the body."""
    first, _, rest = text.partition("\n")
    try:
        header = json.loads(first)
    except ValueError:
        return None, None
    try:
        body = json.loads(rest) if rest.strip() else None
    except ValueError:
        body = None
    return (header if isinstance(header, dict) else None), (body if isinstance(body, dict) else None)


def list_crashes(root=None, name=None, limit=50):
    """The crash reports iOS holds (ikernel writes one when a process dies of a fault or an
    abort, kernel/crashreport.cpp), the newest first: file, process, when, and why."""
    found = []
    try:
        files = [f for f in crash_folder(root).iterdir() if f.suffix == ".ips" and f.is_file()]
    except OSError:
        files = []
    files.sort(key=lambda f: f.stat().st_mtime, reverse=True)
    for file in files:
        try:
            with open(file, "rb") as f:
                text = f.read(CRASH_REPORT_LIMIT).decode("utf-8", "replace")
        except OSError:
            continue
        header, body = _crash_parts(text)
        header = header or {}
        process = header.get("name") or header.get("app_name") or file.stem
        if name and name not in (process, header.get("bundleID")):
            continue
        entry = {"file": file.name, "process": process, "time": header.get("timestamp", ""), "size": file.stat().st_size}
        if header.get("bundleID"):
            entry["bundle"] = header["bundleID"]
        exception = (body or {}).get("exception") or {}
        if exception.get("type"):
            entry["exception"] = " ".join(x for x in (exception.get("type"), exception.get("signal") and f"({exception['signal']})") if x)
        found.append(entry)
        if len(found) >= max(1, min(int(limit), 500)):
            break
    return {"reports": found}


def _crash_frames(body, thread, limit):
    images = body.get("usedImages") or []
    lines = []
    for n, frame in enumerate((thread.get("frames") or [])[:limit]):
        index = frame.get("imageIndex", -1)
        image = images[index] if isinstance(index, int) and 0 <= index < len(images) else {}
        offset = frame.get("imageOffset", 0)
        address = (image.get("base") or 0) + offset
        symbol = frame.get("symbol")
        where = f"{symbol} + {frame.get('symbolLocation', 0)}" if symbol else f"{image.get('base') or 0:#x} + {offset}"
        lines.append(f"{n:<3} {image.get('name') or '???':<30} {address:#018x} {where}")
    return lines


def read_crash(file=None, root=None, name=None, frames=40):
    """One report: the newest (of a process, if `name` is given) or the one `file` names. Its
    text whole, and a short reading of it: why it ended, the thread that crashed with its
    frames as image + offset, and the images that are not the system's (tweaks, an app's own)."""
    folder = crash_folder(root)
    if file is None:
        reports = list_crashes(root, name, 1)["reports"]
        if not reports:
            raise ValueError("no crash report" + (f" of {name}" if name else ""))
        file = reports[0]["file"]
    if not isinstance(file, str) or "/" in file or file.startswith(".") or not file.endswith(".ips"):
        raise ValueError("a report is named by its file name, as `crash list` gives it")
    target = folder / file
    if target.is_symlink() or not target.is_file():
        raise ValueError("no such crash report")
    with open(target, "rb") as f:
        text = f.read(CRASH_REPORT_LIMIT).decode("utf-8", "replace")
    answer = {"file": file, "text": text}
    header, body = _crash_parts(text)
    if not body:
        return answer
    summary = []
    summary.append(f"Process: {body.get('procName') or (header or {}).get('name', '?')} [{body.get('pid', '?')}]  {body.get('procPath', '')}")
    exception = body.get("exception") or {}
    summary.append("Exception: " + " ".join(str(x) for x in (exception.get("type", "?"), exception.get("signal") and f"({exception['signal']})", exception.get("subtype")) if x))
    if exception.get("codes"):
        summary.append(f"Codes: {exception['codes']}")
    for library, words in (body.get("asi") or {}).items():
        for word in words if isinstance(words, list) else [words]:
            summary.append(f"{library}: {word}")
    threads = body.get("threads") or []
    crashed = body.get("faultingThread", 0)
    if isinstance(crashed, int) and 0 <= crashed < len(threads):
        thread = threads[crashed]
        summary.append(f"Thread {crashed} crashed" + (f" ({thread['name']})" if thread.get("name") else thread.get("queue") and f" ({thread['queue']})" or "") + ":")
        summary += _crash_frames(body, thread, max(1, min(int(frames), 512)))
    others = [image for image in body.get("usedImages") or []
              if isinstance(image.get("path"), str) and image["path"] and not image["path"].startswith(("/System/", "/usr/lib/", "/private/preboot/Cryptexes/"))]
    if others:
        summary.append("Images that are not the system's:")
        summary += [f"  {image.get('base', 0):#x} {image.get('path')}" for image in others[:40]]
    answer["summary"] = summary
    return answer


def trim_logs(root=None, limit=LOG_LIMIT, keep=LOG_KEEP):
    """Cuts the logs that grew long to their last part. The writers append (O_APPEND), so they
    go on at the new end; a line written in the same instant can be lost."""
    try:
        files = list(log_folder(root).glob("*.log"))
    except OSError:
        return
    for file in files:
        try:
            if file.stat().st_size <= limit:
                continue
            with open(file, "r+b") as f:
                f.seek(-keep, os.SEEK_END)
                tail = f.read()
                tail = tail[tail.find(b"\n") + 1:]
                f.seek(0)
                f.truncate()
            with open(file, "ab") as f:
                f.write(b"[Carryseed cut the log here]\n" + tail)
        except OSError:
            pass


def trim_logs_forever():
    while True:
        time.sleep(20)
        trim_logs()


def springboard_answers(fifo=None, data=None, tries=8, wait=2.5):
    """Whether SpringBoard answers a question (its own process id, asked by idroid-installd).
    One that hangs while starting, in a tweak's constructor for one, runs but never does."""
    for _ in range(tries):
        answer = _ask_installd(b"-alive\n", "springboard-alive", fifo, data, wait)
        if answer and answer.strip().isdigit() and int(answer) > 0:
            return True
    return False


def watch_springboard(before, tweak=None, settle=6.0, timeout=40.0, proc="/proc", data=None, now=time.monotonic, sleep=time.sleep,
                      answers=springboard_answers):
    """After SpringBoard was told to restart: waits for the new one and says how it went.
    "loaded": it stays up and answers, with `tweak` (a tweak's name; None: any) mapped where
    one was to be. "not loaded": up, without it. "crashed": it ended again, or is in safe
    mode. "hung": it runs but does not answer (stuck while starting). "not restarted": no new
    SpringBoard within the timeout. `before`: its process ids when the restart was asked for."""
    deadline = now() + timeout
    seen, crashes, up_since, current = set(before), 0, None, None
    while now() < deadline:
        pids = [p for p in guest_processes("SpringBoard", proc) if p not in before]
        if pids and pids[-1] != current:
            if current is not None and current not in pids:
                crashes += 1
            current, up_since = pids[-1], now()
        elif not pids and current is not None:
            crashes += 1
            current, up_since = None, None
        if packages_state(data).get("safeMode") or crashes >= 2:
            return "crashed"
        if current is not None and now() - up_since >= settle:
            if crashes:
                return "crashed"
            if not answers(data=data):
                # Unless it ended meanwhile, which is a crash.
                return "hung" if current in guest_processes("SpringBoard", proc) else "crashed"
            if tweak is None:
                return "loaded"
            return "loaded" if process_maps(current, f"/{tweak}.dylib", proc) else "not loaded"
        sleep(0.25)
    return "crashed" if crashes else "not restarted"


def end_safe_mode(fifo=None, root=None, hung=False):
    """Has SpringBoard start with tweaks again after the one that crashed it was taken out:
    ikernel ends its safe mode when it finds this file (kernel/proc.cpp), at the restart.
    hung: SpringBoard is stuck and will not restart by being asked, so its processes are
    ended here (they are processes of this VM) and launchd starts it again."""
    marker = Path(root or DATA / "root") / "private/var/idroid/safe-mode-reset"
    try:
        marker.write_bytes(b"")
    except OSError:
        return False
    if hung:
        for pid in guest_processes("SpringBoard"):
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        return True
    return restart_springboard(fifo)


def failed_start(how):
    return how in ("crashed", "hung")


def recover_springboard(fifo=None, root=None, data=None, hung=False, tries=4, wait=10.0):
    """After what broke SpringBoard was taken out: ends safe mode and says whether a SpringBoard
    with tweaks came up. The one in safe mode has only just been started when the crash is
    seen, and while it starts it does not hear the request to restart: it is asked once it
    answers, and again if ikernel has not taken the reset file (which it does when the next
    SpringBoard starts). Left in safe mode, the next tweak installed would be called crashed."""
    marker = Path(root or DATA / "root") / "private/var/idroid/safe-mode-reset"
    for _ in range(tries):
        if not hung:
            springboard_answers(fifo, data)
        before = guest_processes("SpringBoard")
        if not end_safe_mode(fifo, root, hung):
            return False
        deadline = time.monotonic() + wait
        while marker.exists() and time.monotonic() < deadline:
            time.sleep(0.25)
        if not marker.exists():
            time.sleep(0.25)  # (ikernel removes safe mode's note right after the reset file)
            return watch_springboard(before, None, data=data) == "loaded"
    return False


def crash_words(root=None, lines=40, current=False):
    """The end of what the SpringBoard that crashed printed (its log of the run before), or,
    current, of what the one that hangs has printed."""
    for previous in ((False,) if current else (True, False)):
        found = read_log(SPRINGBOARD, lines, None, previous, root)["lines"]
        if found:
            return found
    return []


def tweak_folder(data=None):
    prefix = _jb_prefix(data)
    if prefix is None:
        raise ValueError("packages are not set up on this device: turn on Packages and Tweaks first")
    return prefix + "/usr/lib/TweakInject"


def install_tweak(name, dylib, plist, fifo=None, data=None, root=None):
    """A tweak as its two files: NAME.dylib (signed, at least ad hoc) and NAME.plist (its
    filter). Puts them where ElleKit looks and restarts what the filter names."""
    if not isinstance(name, str) or not _TWEAK_NAME.match(name):
        raise ValueError("name must be letters, digits, and . _ + -")
    if not isinstance(dylib, bytes) or dylib[:4] not in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf"):
        raise ValueError("the dylib is not a Mach-O file")
    bundles = _filter_bundles(plist)
    if not bundles:
        raise ValueError("the filter names no bundle (Filter > Bundles)")
    folder = tweak_folder(data)
    before = guest_processes("SpringBoard")
    push_file(f"{folder}/{name}.plist", plist, 0o644, "root", root)
    push_file(f"{folder}/{name}.dylib", dylib, 0o755, "root", root)
    answer = {"installed": name, "folder": folder, "reloaded": reload_bundles(bundles, fifo, data)}
    if answer["reloaded"].get(SPRINGBOARD) == "restarted":
        # SpringBoard is the one program a broken tweak takes the whole screen with: see that
        # it comes up with the tweak in it, and take the tweak out again if it does not.
        answer["springboard"] = watch_springboard(before, name, data=data)
        if failed_start(answer["springboard"]):
            answer["log"] = crash_words(root, current=answer["springboard"] == "hung")
            for file in (f"{folder}/{name}.dylib", f"{folder}/{name}.plist"):
                try:
                    guest_path(file, root).unlink()
                except (OSError, ValueError):
                    pass
            answer["installed"] = None
            answer["removed"] = name
            answer["recovered"] = recover_springboard(fifo, root, data, answer["springboard"] == "hung")
        elif answer["springboard"] == "not restarted":
            # No SpringBoard at all any more: launchd restarts iOS when SpringBoard crashes three
            # times in about a minute (a second crashing tweak soon after the first does it),
            # and the device stops. The tweak does not stay in for the next start.
            for file in (f"{folder}/{name}.dylib", f"{folder}/{name}.plist"):
                try:
                    guest_path(file, root).unlink()
                except (OSError, ValueError):
                    pass
            answer["installed"] = None
            answer["removed"] = name
            answer["recovered"] = False
    return answer


def list_tweaks(data=None, root=None):
    """The tweaks in ElleKit's folder: name, the bundles of its filter, the dylib's size."""
    try:
        folder = guest_path(tweak_folder(data) + "/x", root).parent
    except ValueError:
        return []
    found = []
    for dylib in sorted(folder.glob("*.dylib")):
        try:
            bundles = _filter_bundles(dylib.with_suffix(".plist").read_bytes())
        except (OSError, ValueError):
            bundles = []
        found.append({"name": dylib.stem, "bundles": bundles, "size": dylib.stat().st_size})
    loaded = tweaks_loaded([tweak["name"] for tweak in found])
    for tweak in found:
        tweak["loadedIn"] = loaded[tweak["name"]]
    return found


def tweak_files(package, fifo=None, data=None):
    """The names of the tweaks a package installed (its NAME.dylib files in the tweaks' folder,
    under either of its two names), from dpkg's list of the package's files."""
    prefix = _jb_prefix(data)
    if prefix is None or not re.fullmatch(r"[a-z0-9][a-z0-9.+-]+", package or ""):
        return []
    listed = run_command([prefix + "/usr/bin/dpkg", "-L", package], "root", 60, None, fifo, data)
    if listed.get("code") != 0:
        return []
    found = re.findall(r"^.*/(?:DynamicLibraries|TweakInject)/([^/\n]+)\.dylib$", listed.get("output") or "", re.M)
    return [name for name in found if _TWEAK_NAME.match(name)]


def tweak_package(name, fifo=None, data=None):
    """The package that installed the tweak NAME, or None when it was put there loose."""
    prefix = _jb_prefix(data)
    if prefix is None:
        return None
    try:
        owner = run_command([prefix + "/usr/bin/dpkg", "-S", f"*/{name}.dylib"], "root", 60, None, fifo, data)
    except (OSError, ValueError):
        return None
    if owner.get("code") != 0:
        return None
    for line in (owner.get("output") or "").splitlines():
        package, _, path = line.partition(": ")
        if re.search(r"/(?:DynamicLibraries|TweakInject)/" + re.escape(name) + r"\.dylib$", path) \
                and re.fullmatch(r"[a-z0-9][a-z0-9.+-]+", package):
            return package
    return None


def remove_tweak(name, fifo=None, data=None, root=None):
    """Removes a tweak: one install_tweak put there by deleting its two files, one a package
    installed by removing the package, so that dpkg does not go on listing it."""
    if not isinstance(name, str) or not _TWEAK_NAME.match(name):
        raise ValueError("name must be letters, digits, and . _ + -")
    folder = tweak_folder(data)
    dylib = guest_path(f"{folder}/{name}.dylib", root)
    plist = dylib.with_suffix(".plist")
    if not dylib.is_file():
        raise ValueError("no such tweak")
    try:
        bundles = _filter_bundles(plist.read_bytes())
    except (OSError, ValueError):
        bundles = []
    before = guest_processes("SpringBoard")
    answer = {"removed": name}
    package = tweak_package(name, fifo, data)
    if package:
        gone = run_command([_jb_prefix(data) + "/usr/bin/dpkg", "-r", package], "root", 120, None, fifo, data)
        if gone.get("code") != 0:
            raise ValueError(f"dpkg could not remove {package}: " + (gone.get("output") or gone.get("result") or "")[-300:].strip())
        answer["package"] = package
    else:
        dylib.unlink()
        try:
            plist.unlink()
        except OSError:
            pass
    answer["reloaded"] = reload_bundles(bundles, fifo, data)
    if answer["reloaded"].get(SPRINGBOARD) == "restarted":
        if packages_state(data).get("safeMode"):
            # What put SpringBoard into safe mode may be this tweak: tweaks load again now.
            answer["springboard"] = "restarted" if recover_springboard(fifo, root, data) else "not up"
        else:
            answer["springboard"] = "restarted" if watch_springboard(before, None, data=data) == "loaded" else "not up"
    return answer


def install_deb(deb, fifo=None, data=None, root=None):
    """A package: dpkg installs it inside iOS, as root, with its scripts."""
    if not isinstance(deb, bytes) or not deb.startswith(b"!<arch>\n"):
        raise ValueError("not a .deb file")
    prefix = _jb_prefix(data)
    if prefix is None:
        raise ValueError("packages are not set up on this device: turn on Packages and Tweaks first")
    place = f"{prefix}/tmp/carryseed-{secrets.token_hex(4)}.deb"
    push_file(place, deb, 0o644, "root", root)

    def filters():
        # The filters in ElleKit's folder, to see which this package brought or changed.
        try:
            folder = guest_path(prefix + "/usr/lib/TweakInject/x", root).parent
            return {f.name: (f.stat().st_mtime_ns, f.stat().st_size, f) for f in folder.glob("*.plist")}
        except (OSError, ValueError):
            return {}

    before = filters()
    springboards = guest_processes("SpringBoard")
    try:
        package = run_command([prefix + "/usr/bin/dpkg-deb", "-f", place, "Package"], "root", 30, None, fifo, data)
        package = (package.get("output") or "").strip() if package.get("code") == 0 else ""
        answer = run_command([prefix + "/usr/bin/dpkg", "-i", place], "root", 600, None, fifo, data)
        answer["package"] = package or None
        bundles = []
        if answer.get("code") == 0:
            # What to restart: the programs of every tweak the package has (its dylib may be
            # new where its filter is the same file as before), and of any filter that changed.
            own = {name + ".plist" for name in tweak_files(package, fifo, data)}
            for name, (mtime, size, file) in filters().items():
                if name in own or before.get(name, (None, None))[:2] != (mtime, size):
                    try:
                        bundles += [b for b in _filter_bundles(file.read_bytes()) if b not in bundles]
                    except (OSError, ValueError):
                        pass
        answer["reloaded"] = reload_bundles(bundles, fifo, data)
        if answer["reloaded"].get(SPRINGBOARD) == "restarted":
            answer["springboard"] = watch_springboard(springboards, None, data=data)
            if failed_start(answer["springboard"]) and re.fullmatch(r"[a-z0-9][a-z0-9.+-]+", package):
                # As for a loose tweak: the package that crashed SpringBoard is taken off again.
                answer["log"] = crash_words(root, current=answer["springboard"] == "hung")
                gone = run_command([prefix + "/usr/bin/dpkg", "-r", package], "root", 120, None, fifo, data)
                answer["removed"] = package if gone.get("code") == 0 else None
                answer["recovered"] = recover_springboard(fifo, root, data, answer["springboard"] == "hung")
        return answer
    finally:
        try:
            guest_path(place, root).unlink()
        except (OSError, ValueError):
            pass


def uninstall_app(bundle, fifo=None, root=None):
    _validate_bundle(bundle)
    if not any(app["bundle"] == bundle for app in installed_apps(root)):
        raise ValueError("not an installed app")
    return _send_app_command(b"-uninstall " + bundle.encode() + b"\n", fifo)


def announce_time_zone(fifo=None):
    """Tell the running guest (idroid-installd) to post the time zone notifications. Without a
    reader (the guest is not up), the zone applies at its next boot."""
    try:
        fd = os.open(fifo or DATA / "open-app.fifo", os.O_WRONLY | os.O_NONBLOCK)
    except OSError:
        return False
    try:
        os.write(fd, b"-timezone\n")
        return True
    except OSError:
        return False
    finally:
        os.close(fd)


class Location:
    """The phone's position, from the Mac app (POST /api/location): saved in /data/location and
    given to the guest's idroid-installd, which hands it to locationd as a simulated location
    (guest/installer). locationd forgets it when it restarts, so it goes again after every boot
    (each new Home Screen: SpringBoard's home-ready file, made anew at each boot) and whenever
    locationd is a new process (iOS restarts it when it ends, and it ends under memory pressure):
    each pair of the two gets it once."""

    def __init__(self, saved=None, fifo=None, ready=None, proc=None):
        self.saved = saved or DATA / "location"
        self.fifo = fifo or DATA / "open-app.fifo"
        self.ready = ready or DATA / "root/private/var/idroid/home-ready"
        self.proc = proc or Path("/proc")
        self.lock = threading.Lock()
        self.given = None  # the boot and locationd (_boot) that have the saved state

    @staticmethod
    def parse(data):
        """A position (latitude, longitude: degrees; accuracy: metres) or None for none."""
        if not isinstance(data, dict):
            raise ValueError("expected an object")
        if data.get("off") is True:
            return None
        try:
            lat, lon = float(data["latitude"]), float(data["longitude"])
            acc = float(data.get("accuracy", 65))
        except (KeyError, TypeError, ValueError):
            raise ValueError("latitude and longitude are numbers")
        if not (-90 <= lat <= 90 and -180 <= lon <= 180 and 0 < acc < 100000):
            raise ValueError("position out of range")
        return {"latitude": lat, "longitude": lon, "accuracy": acc}

    @staticmethod
    def line(state):
        if state is None:
            return b"-location off\n"
        return ("-location %.7f %.7f %.1f\n" % (state["latitude"], state["longitude"],
                                                  state["accuracy"])).encode()

    def _boot(self):
        """The boot (home-ready's inode and time) and locationd's process (its pid, None while it
        is not running); None before the Home Screen."""
        try:
            st = self.ready.stat()
        except OSError:
            return None
        return (st.st_ino, st.st_mtime_ns, self._locationd())

    def _locationd(self):
        """locationd's pid, or None: iOS's processes are this system's (ikernel), named so."""
        try:
            entries = os.listdir(self.proc)
        except OSError:
            return None
        for entry in entries:
            if not entry.isdigit():
                continue
            try:
                if (self.proc / entry / "comm").read_bytes() == b"locationd\n":
                    return int(entry)
            except OSError:
                continue
        return None

    def _load(self):
        try:
            text = self.saved.read_text()
        except FileNotFoundError:
            return False, None
        return True, self.parse(json.loads(text))

    def _give(self, state):
        """Write the line to the running guest; False when it is not up."""
        try:
            fd = os.open(self.fifo, os.O_WRONLY | os.O_NONBLOCK)
        except OSError:
            return False
        try:
            os.write(fd, self.line(state))
            return True
        except OSError:
            return False
        finally:
            os.close(fd)

    def set(self, data):
        state = self.parse(data)
        with self.lock:
            tmp = self.saved.with_name(self.saved.name + ".new")
            tmp.write_text(json.dumps(state if state else {"off": True}) + "\n")
            tmp.replace(self.saved)
            boot = self._boot()
            given = boot is not None and self._give(state)
            self.given = boot if given else None
        return {"location": state, "delivered": given}

    def watch(self, period=5):
        while True:
            try:
                with self.lock:
                    boot = self._boot()
                    if boot is not None and boot != self.given:
                        have, state = self._load()
                        if not have or self._give(state):
                            self.given = boot
            except (OSError, ValueError):
                pass
            time.sleep(period)


def enable_location_services(root=None):
    """Turn Location Services on where nobody has chosen (Settings writes the key when they are
    switched, so an "off" stays off): the Mac gives the phone a position."""
    path = (root or DATA / "root") / "private/var/mobile/Library/Preferences/com.apple.locationd.plist"
    try:
        prefs = plistlib.loads(path.read_bytes())
    except FileNotFoundError:
        prefs = {}
    if "LocationServicesEnabledIn8.0" in prefs:
        return False
    prefs["LocationServicesEnabledIn8.0"] = True
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".new")
    tmp.write_bytes(plistlib.dumps(prefs, fmt=plistlib.FMT_BINARY))
    os.chmod(tmp, 0o600)
    tmp.replace(path)
    return True


def inbox():
    return DATA / "root/private/var/mobile/Media/iDroidInbox"


def queue_ipa(source, size):
    directory = inbox()
    jobs = DATA / "root/private/var/idroid/install-jobs"
    directory.mkdir(parents=True, exist_ok=True)
    jobs.mkdir(parents=True, exist_ok=True)
    entry = f"{time.time_ns()}-{secrets.token_hex(8)}"
    part = directory / (entry + ".part")
    job = jobs / entry
    part.mkdir(mode=0o700)
    try:
        app, bundle = extract_ipa(source, part)
        # trackedInstall checks for this regular file before writing any receipts.
        with job.open("x") as f:
            f.write(f"{' '.join(app.splitlines())}\n{size}\nwaiting\n")
        part.rename(directory / entry)
    except Exception:
        shutil.rmtree(part, ignore_errors=True)
        job.unlink(missing_ok=True)
        raise

    try:
        fd = os.open(directory / ".wake", os.O_WRONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
        try:
            if stat.S_ISFIFO(os.fstat(fd).st_mode):
                os.write(fd, b"x")
        finally:
            os.close(fd)
    except OSError as e:
        # Already published. The daemon scans at startup even without a wake.
        if e.errno not in (errno.ENOENT, errno.ENXIO):
            print(f"[web-panel] cannot wake installer: {e}", flush=True)
    return {"entry": entry, "app": app, "bundle": bundle}


def install_result(entry):
    results = inbox() / ".results"
    try:
        directory = os.open(results, os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            fd = os.open(entry, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=directory)
        finally:
            os.close(directory)
        with os.fdopen(fd, encoding="utf-8") as receipt:
            state, _, detail = receipt.read(65536).partition("\n")
    except FileNotFoundError:
        return {"state": "pending"}
    return {"state": state, "detail": detail,
            "done": state in ("installed", "invalid", "failed", "restored")}


def _host_matches(url_header: str, host_header: str) -> bool:
    parsed = urlparse(url_header)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        return False
    return parsed.netloc.lower() == host_header.strip().lower()


def make_handler(bridge: PanelBridge, battery: Battery, location: "Location" = None):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def _same_origin_ok(self, content_type="application/json") -> bool:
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
            if ctype != content_type:
                return False
            return True

        def _json(self, state, status=HTTPStatus.OK):
            payload = json.dumps(state).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def _develop(self, what, data):
            def blob(key):
                value = data.get(key)
                if not isinstance(value, str):
                    raise ValueError(f"{key} is missing")
                return base64.b64decode(value, validate=True)
            if what == "push":
                return {"size": push_file(data.get("path"), blob("data"), data.get("mode", 0o644), data.get("owner"))}
            if what == "pull":
                return {"data": base64.b64encode(pull_file(data.get("path"))).decode()}
            if what == "exec":
                return run_command(data.get("argv"), data.get("user", "root"), data.get("timeout", 60), data.get("cwd"))
            if what == "kill":
                return {"result": kill_app(data.get("bundle")) or "iOS does not answer"}
            if what == "tweak":
                if "deb" in data:
                    return install_deb(blob("deb"))
                if "remove" in data:
                    return remove_tweak(data.get("remove"))
                return install_tweak(data.get("name"), blob("dylib"), blob("plist"))
            if what == "tweaks":
                return {"tweaks": list_tweaks(), "packages": packages_state()}
            if what == "crashes":
                return list_crashes(name=data.get("name"), limit=data.get("limit", 50))
            if what == "crash":
                return read_crash(data.get("file"), name=data.get("name"), frames=data.get("frames", 40))
            if what == "log":
                return read_log(data.get("bundle", SPRINGBOARD), data.get("lines", 200), data.get("match"), bool(data.get("previous")))
            raise ValueError("no such development request")

        def do_GET(self):
            if self.path in ("/", "/index.html"):
                body = HTML_PAGE.encode("utf-8")
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif re.fullmatch(r"/api/install/[0-9]+-[0-9a-f]{16}", self.path):
                try:
                    self._json(install_result(self.path.rsplit("/", 1)[1]))
                except (OSError, UnicodeError):
                    self._json({"error": "Cannot read receipt"}, HTTPStatus.INTERNAL_SERVER_ERROR)
            elif self.path == "/api/apps":
                self._json({"apps": installed_apps()})
            elif self.path == "/api/ready":
                # The Home Screen is up (idroid-installd's home-ready, gone before each boot).
                self._json({"ready": (DATA / "root/private/var/idroid/home-ready").exists()})
            elif self.path == "/api/front":
                self._json({"bundle": front_app()})
            elif self.path == "/api/battery":
                self._json(battery.snapshot())
            elif self.path == "/api/packages":
                self._json(packages_state())
            elif self.path == "/api/tweak-apps":
                self._json(tweak_apps())
            elif self.path == "/api/setup":
                path = Path(os.environ.get("IDROID_SETUP_STATUS", "/data/setup.json"))
                try:
                    status = json.loads(path.read_text())
                except (OSError, ValueError):
                    status = {"stage": "boot"}
                with bridge.lock:
                    ready = bridge.connected and bridge.frames > 0
                self._json(dict(status, ready=ready))
            elif self.path == "/api/status":
                with bridge.lock:
                    payload = json.dumps(
                        {
                            "connected": bridge.connected,
                            "power": bridge.power,
                            "width": bridge.width,
                            "height": bridge.height,
                            "frames": bridge.frames,
                        }
                    ).encode("utf-8")
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)
            elif self.path == "/frame.jpg":
                with bridge.looking():
                    picture = bridge.picture()
                if not picture:
                    self.send_error(HTTPStatus.SERVICE_UNAVAILABLE, "no frame yet")
                    return
                jpg = picture[1]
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
                    with bridge.looking():
                        while True:
                            with bridge.cond:
                                while bridge.frames == last_seq or bridge.raw is None:
                                    bridge.cond.wait(timeout=2.0)
                            picture = bridge.picture()
                            if not picture:
                                continue  # the link was lost meanwhile
                            last_seq, jpg = picture
                            self.wfile.write(
                                b"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: "
                                + str(len(jpg)).encode()
                                + b"\r\n\r\n"
                                + jpg
                                + b"\r\n"
                            )
                            self.wfile.flush()
                except Exception:
                    pass
            else:
                self.send_error(HTTPStatus.NOT_FOUND)

        def _install(self):
            self.close_connection = True  # An early rejection leaves unread body bytes.
            if not self._same_origin_ok("application/octet-stream"):
                self._json({"error": "Expected same-origin binary upload"}, HTTPStatus.FORBIDDEN)
                return
            lengths = self.headers.get_all("Content-Length", [])
            if (self.headers.get("Transfer-Encoding") or len(lengths) != 1
                    or not re.fullmatch(r"[0-9]{1,20}", lengths[0])):
                self._json({"error": "Expected Content-Length"}, HTTPStatus.LENGTH_REQUIRED)
                return
            size = int(lengths[0])
            if size > MAX_UPLOAD:
                self._json({"error": "IPA exceeds 4 GiB"}, HTTPStatus.REQUEST_ENTITY_TOO_LARGE)
                return
            try:
                with tempfile.TemporaryFile(dir=DATA) as upload:
                    remaining = size
                    while remaining:
                        chunk = self.rfile.read(min(remaining, 1024 * 1024))
                        if not chunk:
                            raise ValueError("Incomplete upload")
                        upload.write(chunk)
                        remaining -= len(chunk)
                    upload.seek(0)
                    result = queue_ipa(upload, size)
            except EncryptedIPA as e:
                self._json({"error": str(e)}, HTTPStatus.BAD_REQUEST)
                return
            except (ValueError, zipfile.BadZipFile, RuntimeError, EOFError, zlib.error,
                    FileExistsError, NotADirectoryError, IsADirectoryError) as e:
                self._json({"error": f"Invalid IPA: {e}"}, HTTPStatus.BAD_REQUEST)
                return
            except OSError as e:
                print(f"[web-panel] install failed: {e}", flush=True)
                self._json({"error": "Cannot stage IPA"}, HTTPStatus.INTERNAL_SERVER_ERROR)
                return
            name = parse_qs(urlparse(self.path).query).get("name", [result["app"]])[0]
            print(f"[web-panel] queued {name!r} as {result['entry']}", flush=True)
            self._json(result)

        def do_POST(self):
            if self.path.partition("?")[0] == "/api/install":
                self._install()
                return
            if not self._same_origin_ok():
                self.send_error(HTTPStatus.FORBIDDEN, "cross-origin or non-JSON control request rejected")
                return
            n = int(self.headers.get("Content-Length", "0"))
            develop = self.path.startswith("/api/dev/")
            if develop and not develop_enabled():
                self.send_error(HTTPStatus.FORBIDDEN, "development is off for this device")
                return
            if develop and n > DEVELOP_FILE_LIMIT * 4 // 3 + 65536:
                self.send_error(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, "the file is too large")
                self.close_connection = True
                return
            if self.path == "/api/paste" and n > (PASTE_IMAGE_LIMIT * 4 // 3 + 4096):
                self.send_error(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, "the picture is too large")
                self.close_connection = True
                return
            raw = self.rfile.read(n) if n > 0 else b"{}"
            try:
                data = json.loads(raw.decode("utf-8"))
            except Exception:
                self.send_error(HTTPStatus.BAD_REQUEST)
                return
            if self.path == "/api/battery":
                try:
                    state = battery.update(data)
                except ValueError as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                    return
                except OSError:
                    self.send_error(HTTPStatus.INTERNAL_SERVER_ERROR, "could not save battery settings")
                    return
                self._json(state)
                return
            if self.path == "/api/timezone":
                # A 400 stops the Mac client's retries. Zone data arrives during setup.
                if not (DATA / "root/private/var/.data-volume").is_file():
                    self.send_error(HTTPStatus.SERVICE_UNAVAILABLE, "waiting for iOS")
                    return
                try:
                    changed = set_time_zone(data.get("zone"))
                except ValueError as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                    return
                except OSError:
                    self.send_error(HTTPStatus.INTERNAL_SERVER_ERROR, "could not set the time zone")
                    return
                self._json({"zone": data.get("zone"), "changed": changed,
                            "announced": changed and announce_time_zone()})
                return
            if self.path == "/api/open":
                try:
                    self._json({"opened": open_app(data.get("bundle"))})
                except ValueError as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                return
            if self.path == "/api/paste":
                try:
                    # {"text": ...}, or {"image": a PNG in base64}: what the Mac's user copied.
                    if isinstance(data, dict) and isinstance(data.get("image"), str) and data.get("text") is None:
                        try:
                            png = base64.b64decode(data["image"], validate=True)
                        except binascii.Error:
                            raise ValueError("image is not base64") from None
                        self._json({"result": paste_image(png)})
                    else:
                        self._json({"result": paste_text(data.get("text") if isinstance(data, dict) else None)})
                except ValueError as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                except OSError:
                    self.send_error(HTTPStatus.INTERNAL_SERVER_ERROR, "could not leave the text")
                return
            if develop:
                try:
                    self._json(self._develop(self.path[len("/api/dev/"):], data if isinstance(data, dict) else {}))
                except (ValueError, binascii.Error) as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                except OSError as e:
                    self.send_error(HTTPStatus.INTERNAL_SERVER_ERROR, e.strerror or "could not do it")
                return
            if self.path == "/api/respring":
                self._json({"restarted": restart_springboard()})
                return
            if self.path == "/api/tweak-apps":
                try:
                    self._json({"picked": set_tweak_apps(data.get("bundles") if isinstance(data, dict) else None)})
                except ValueError as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                except OSError:
                    self.send_error(HTTPStatus.INTERNAL_SERVER_ERROR, "could not save the apps")
                return
            if self.path == "/api/uninstall":
                try:
                    bundle = data.get("bundle") if isinstance(data, dict) else None
                    self._json({"queued": uninstall_app(bundle)})
                except ValueError as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                return
            if self.path == "/api/location":
                if location is None:
                    self.send_error(HTTPStatus.NOT_FOUND)
                    return
                try:
                    self._json(location.set(data))
                except ValueError as e:
                    self.send_error(HTTPStatus.BAD_REQUEST, str(e))
                except OSError:
                    self.send_error(HTTPStatus.INTERNAL_SERVER_ERROR, "could not save the location")
                return
            if self.path == "/api/touch":
                bridge.touch(int(data.get("phase", 0)), float(data.get("x", 0.5)), float(data.get("y", 0.5)))
            elif self.path == "/api/key":
                bridge.key(str(data.get("name", "")))
            elif self.path == "/api/swipe":
                bridge.swipe(
                    float(data.get("x0", 0.5)),
                    float(data.get("y0", 0.99)),
                    float(data.get("x1", 0.5)),
                    float(data.get("y1", 0.4)),
                    float(data.get("duration", 0.25)),
                )
            else:
                self.send_error(HTTPStatus.NOT_FOUND)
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
    ap.add_argument("--battery-socket")
    ap.add_argument("--battery-state", type=Path)
    args = ap.parse_args()

    battery = Battery(args.battery_state)
    if args.battery_socket:
        threading.Thread(target=battery.feed, args=(args.battery_socket,), daemon=True).start()
    bridge = PanelBridge(args.panel_host, args.panel_port)
    bridge.start()
    location = Location()
    threading.Thread(target=location.watch, daemon=True).start()
    if develop_enabled():
        threading.Thread(target=trim_logs_forever, daemon=True).start()
    srv = ThreadingHTTPServer((args.listen_host, args.listen_port), make_handler(bridge, battery, location))
    print(f"[web-panel] listening on http://{args.listen_host}:{args.listen_port}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
