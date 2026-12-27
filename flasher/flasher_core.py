"""MTG Dial Flasher - everything except the window: firmware packages, GitHub releases,
serial ports and running esptool. Kept separate from the GUI so it can be tested alone."""
import contextlib
import hashlib
import io
import json
import os
import re
import sys
import tempfile
import urllib.request
import zipfile

APP_NAME = "MTG Dial Flasher"
APP_VERSION = "0.1.0"
ESPRESSIF_VID = 0x303A

BOARDS = {
    "m5dial": {
        "label": "M5Stack Dial",
        "download_help": (
            "Put the Dial in download mode:\n"
            "1. Unplug USB.\n"
            "2. Take off the orange frame and hold the G0 button on the Stamp\n"
            "   (the round '0' on its label).\n"
            "3. Plug USB back in, then let go of G0.\n"
            "4. Click Flash again. Unplug and replug when it finishes."
        ),
    },
    "waveshare-knob": {
        "label": "Waveshare 1.8\" Knob",
        "download_help": (
            "Put the knob in download mode:\n"
            "1. Unplug USB.\n"
            "2. Hold the BOOT button.\n"
            "3. Plug USB back in, then let go.\n"
            "4. Click Flash again. Unplug and replug when it finishes.\n\n"
            "No port showing up? Flip the USB-C plug over: one way connects the\n"
            "main chip, the other way connects the knob's second chip."
        ),
    },
}


# ---------------------------------------------------------------- paths & config
def app_dir():
    """Folder the program runs from (next to the .exe when frozen)."""
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


def bundled_dir():
    """Firmware packed inside the .exe by PyInstaller, or ./firmware when run from source."""
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(base, "firmware")


def data_dir():
    root = os.environ.get("APPDATA") or os.path.join(os.path.expanduser("~"), ".config")
    d = os.path.join(root, "MTGDialFlasher")
    os.makedirs(os.path.join(d, "downloads"), exist_ok=True)
    return d


def load_config():
    path = os.path.join(data_dir(), "config.json")
    cfg = {"github_repo": "", "check_on_start": True}
    try:
        with open(path) as f:
            cfg.update(json.load(f))
    except (OSError, ValueError):
        pass
    return cfg


def save_config(cfg):
    with open(os.path.join(data_dir(), "config.json"), "w") as f:
        json.dump(cfg, f, indent=2)


# ---------------------------------------------------------------- versions
def parse_version(v):
    """'v1.2.3' / '1.2' -> (1, 2, 3); anything unparseable sorts lowest."""
    nums = re.findall(r"\d+", str(v or ""))
    return tuple(int(n) for n in nums[:3]) + (0,) * (3 - len(nums[:3])) if nums else (-1, 0, 0)


# ---------------------------------------------------------------- firmware packages
class FirmwareError(Exception):
    pass


class Package:
    """A firmware zip: manifest.json + the .bin files it lists."""

    def __init__(self, path, source):
        self.path = path
        self.source = source  # "bundled", "local", "downloaded", "file"
        try:
            with zipfile.ZipFile(path) as z:
                self.manifest = json.loads(z.read("manifest.json"))
                names = set(z.namelist())
        except (OSError, KeyError, ValueError, zipfile.BadZipFile) as e:
            raise FirmwareError("%s is not a valid firmware package (%s)" % (os.path.basename(path), e))
        parts = self.manifest.get("parts") or []
        if not parts:
            raise FirmwareError("%s lists no firmware parts" % os.path.basename(path))
        for p in parts:
            if p.get("file") not in names:
                raise FirmwareError("%s is missing %s" % (os.path.basename(path), p.get("file")))
            int(str(p.get("offset")), 0)  # raises ValueError on a bad offset
        self.board = self.manifest.get("board", "")
        self.version = str(self.manifest.get("version", "?"))
        self.chip = self.manifest.get("chip", "esp32s3")

    def label(self):
        where = {"bundled": "built in", "local": "firmware folder", "downloaded": "GitHub",
                 "file": "chosen file"}.get(self.source, self.source)
        return "v%s  (%s)" % (self.version.lstrip("v"), where)

    def extract(self):
        """Unpack to a temp folder; returns [(offset_str, path), ...]."""
        out = tempfile.mkdtemp(prefix="mtgdial-")
        with zipfile.ZipFile(self.path) as z:
            z.extractall(out)
        return [(str(p["offset"]), os.path.join(out, p["file"])) for p in self.manifest["parts"]]


def find_packages():
    """All valid packages from the built-in, next-to-exe and download folders."""
    found = []
    for folder, source in ((bundled_dir(), "bundled"),
                           (os.path.join(app_dir(), "firmware"), "local"),
                           (os.path.join(data_dir(), "downloads"), "downloaded")):
        if not os.path.isdir(folder):
            continue
        for name in sorted(os.listdir(folder)):
            if name.lower().endswith(".zip"):
                try:
                    found.append(Package(os.path.join(folder, name), source))
                except FirmwareError:
                    pass
    # same file seen twice (running from source: bundled == local) -> keep one
    seen, unique = set(), []
    for p in found:
        key = os.path.realpath(p.path)
        if key not in seen:
            seen.add(key)
            unique.append(p)
    return unique


def newest_for_board(packages, board):
    mine = [p for p in packages if p.board == board]
    return max(mine, key=lambda p: parse_version(p.version)) if mine else None


# ---------------------------------------------------------------- GitHub releases
def _get(url, timeout=15):
    req = urllib.request.Request(url, headers={
        "User-Agent": "%s/%s" % (APP_NAME.replace(" ", ""), APP_VERSION),
        "Accept": "application/vnd.github+json",
    })
    return urllib.request.urlopen(req, timeout=timeout)


def latest_release(repo):
    """Returns {'tag', 'name', 'notes', 'assets': {name: url}} for owner/repo."""
    if not re.fullmatch(r"[\w.-]+/[\w.-]+", repo or ""):
        raise FirmwareError("Set the GitHub repo as owner/name in Settings first.")
    try:
        with _get("https://api.github.com/repos/%s/releases/latest" % repo) as r:
            data = json.load(r)
    except urllib.error.HTTPError as e:
        if e.code == 404:
            raise FirmwareError("No releases found for %s (or the repo is private)." % repo)
        raise FirmwareError("GitHub said %s %s" % (e.code, e.reason))
    except (urllib.error.URLError, OSError) as e:
        raise FirmwareError("Couldn't reach GitHub (%s)." % getattr(e, "reason", e))
    return {
        "tag": data.get("tag_name", ""),
        "name": data.get("name") or data.get("tag_name", ""),
        "notes": data.get("body") or "",
        "assets": {a["name"]: a["browser_download_url"] for a in data.get("assets", [])},
    }


def release_asset_for(release, board):
    pat = re.compile(r"^mtg-dial-%s-.+\.zip$" % re.escape(board))
    for name, url in release["assets"].items():
        if pat.match(name):
            return name, url
    return None, None


def download_package(release, board, progress=None):
    """Downloads (and checks) this board's zip from a release. Returns a Package."""
    name, url = release_asset_for(release, board)
    if not url:
        raise FirmwareError("The latest release has no firmware for this board.")
    dest = os.path.join(data_dir(), "downloads", name)
    tmp = dest + ".part"
    try:
        with _get(url, timeout=60) as r, open(tmp, "wb") as f:
            total = int(r.headers.get("Content-Length") or 0)
            done = 0
            while True:
                chunk = r.read(65536)
                if not chunk:
                    break
                f.write(chunk)
                done += len(chunk)
                if progress and total:
                    progress(100.0 * done / total)
    except (urllib.error.URLError, OSError) as e:
        raise FirmwareError("Download failed (%s)." % getattr(e, "reason", e))
    sha_url = release["assets"].get(name + ".sha256")
    if sha_url:
        try:
            with _get(sha_url) as r:
                want = r.read().decode().split()[0].lower()
        except (urllib.error.URLError, OSError, IndexError):
            want = None
        if want:
            with open(tmp, "rb") as f:
                got = hashlib.sha256(f.read()).hexdigest()
            if got != want:
                os.remove(tmp)
                raise FirmwareError("Downloaded file is corrupt (checksum mismatch). Try again.")
    os.replace(tmp, dest)
    return Package(dest, "downloaded")


# ---------------------------------------------------------------- serial ports
def list_ports():
    """[(device, description, is_espressif)], Espressif boards first."""
    from serial.tools import list_ports as lp
    out = []
    for p in lp.comports():
        esp = p.vid == ESPRESSIF_VID
        desc = p.description or p.device
        if esp:
            desc = "ESP32-S3 board" + (" (download mode)" if p.pid == 0x0009 else "")
        out.append((p.device, desc, esp))
    out.sort(key=lambda t: (not t[2], t[0]))
    return out


# ---------------------------------------------------------------- flashing
class _LineWriter(io.TextIOBase):
    """Turns esptool's printed output into callbacks, one line at a time."""

    def __init__(self, on_line):
        self.on_line, self.buf = on_line, ""

    def write(self, s):
        self.buf += s.replace("\r", "\n")
        while "\n" in self.buf:
            line, self.buf = self.buf.split("\n", 1)
            if line.strip():
                self.on_line(line.rstrip())
        return len(s)

    def flush(self):
        pass


PCT_RE = re.compile(r"\((\d+)\s*%\)|(\d+(?:\.\d+)?)\s*%")


def flash(package, port, erase=False, on_log=None, on_progress=None):
    """Writes a package to the board. Raises FirmwareError with a friendly message."""
    import esptool

    parts = package.extract()
    n = len(parts)
    state = {"part": 0}

    def on_line(line):
        if on_log:
            on_log(line)
        if line.startswith(("Compressed", "Writing at 0x")) and "Compressed" in line:
            state["part"] += 1
        m = PCT_RE.search(line)
        if m and on_progress and line.startswith("Writing"):
            pct = float(m.group(1) or m.group(2))
            part = max(1, state["part"])
            on_progress(min(100.0, ((part - 1) + pct / 100.0) * 100.0 / n), part, n)

    args = ["--chip", package.chip, "--port", port, "--baud", "921600",
            "--before", "default_reset", "--after", "hard_reset", "write_flash", "-z"]
    if erase:
        args.append("--erase-all")
    for off, path in parts:
        args += [off, path]

    writer = _LineWriter(on_line)
    try:
        with contextlib.redirect_stdout(writer), contextlib.redirect_stderr(writer):
            esptool.main(args)
    except SystemExit as e:
        if e.code not in (0, None):
            raise FirmwareError(_friendly(str(e)))
    except Exception as e:  # esptool.FatalError, serial errors, ...
        raise FirmwareError(_friendly(str(e)))
    if on_progress:
        on_progress(100.0, n, n)


def _friendly(msg):
    low = msg.lower()
    if "failed to connect" in low or "no serial data" in low or "wrong boot mode" in low:
        return "CONNECT|Couldn't talk to the board. (%s)" % msg
    if "could not open port" in low or "permissionerror" in low or "access is denied" in low \
            or "cannot configure port" in low:
        return ("PORT|The port is busy or the board keeps restarting. Close any serial monitor "
                "(VS Code, etc.) and try again. (%s)" % msg)
    return msg


# ---------------------------------------------------------------- customizing over USB
ICON_SLOTS = ["Monarch", "Initiative", "Day", "Night", "City's Blessing",
              "Energy", "Experience", "Treasure", "Food", "Gold", "Storm", "Radiation",
              "Poison", "Commander damage"]
ICON_PX = 20
BG_PX = 240
TRANSPARENT = 0xF81F
SEAT_NAMES = ["Red", "Blue", "Green", "Yellow", "Purple", "White"]


class LinkError(Exception):
    pass


class DialLink:
    """Talks to MTG Dial firmware 0.3+ over its USB serial port (see the firmware's USB link)."""

    def __init__(self, port):
        import serial
        self.ser = serial.Serial()
        self.ser.port = port
        self.ser.baudrate = 115200
        self.ser.timeout = 4
        self.ser.dtr = False      # don't toggle the reset lines when opening
        self.ser.rts = False
        try:
            self.ser.open()
        except Exception as e:
            raise LinkError(_friendly(str(e)).split("|")[-1])
        self.board = self.version = None
        self._hello()

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass

    def _send(self, line):
        self.ser.write((line + "\n").encode("utf-8"))
        self.ser.flush()

    def _reply(self, prefixes=("OK", "ERR"), timeout=4.0):
        """Next protocol line, skipping anything else the Dial prints."""
        import time
        end = time.time() + timeout
        while time.time() < end:
            raw = self.ser.readline()
            if not raw:
                continue
            line = raw.decode("utf-8", "replace").strip()
            if line.split(" ", 1)[0] in prefixes:
                return line
        raise LinkError("The Dial didn't answer. Is it running MTG Dial firmware 0.3 or newer?")

    def _ok(self, line):
        if line.startswith("ERR"):
            raise LinkError(line[4:] or "The Dial reported an error.")
        return line[3:] if line.startswith("OK ") else ""

    def _hello(self):
        self.ser.reset_input_buffer()
        for _ in range(2):
            self._send("PING")
            try:
                line = self._reply(("MTGDIAL",), timeout=2.5)
                parts = line.split()
                self.board = parts[1] if len(parts) > 1 else "?"
                self.version = parts[2] if len(parts) > 2 else "?"
                return
            except LinkError:
                continue
        self.close()
        raise LinkError("No answer from the Dial. Make sure it's on (not in download mode) and running "
                        "MTG Dial firmware 0.3 or newer. Flash it first if it's older.")

    def get(self):
        self._send("GET")
        return json.loads(self._ok(self._reply()))

    def set(self, values):
        from urllib.parse import urlencode
        body = urlencode({k: ("" if v is None else v) for k, v in values.items()})
        self._send("SET " + body)
        self._ok(self._reply())

    def imginfo(self):
        self._send("IMGINFO")
        rest = self._ok(self._reply())
        return {k: int(v) for k, v in (p.split("=") for p in rest.split())}

    def history(self):
        self._send("HIST")
        line = self._reply(timeout=6)
        if line.startswith("ERR"):
            raise LinkError("This firmware can't export history yet. Update the Dial to 0.4.0 or newer.")
        return json.loads(self._ok(line))

    def iconlist(self):
        """[(slot, name)] from the Dial; older firmware doesn't know ICONLIST, so fall back."""
        self._send("ICONLIST")
        line = self._reply()
        if line.startswith("ERR"):
            return list(enumerate(ICON_SLOTS))
        out = []
        for part in self._ok(line).split("|"):
            if "=" in part:
                k, v = part.split("=", 1)
                if k.strip().isdigit():
                    out.append((int(k), v.strip()))
        return out or list(enumerate(ICON_SLOTS))

    def put(self, kind, slot, data, progress=None):
        """kind 'I' (icon), 'B' (background), 'F' (font) or 'A' (startup animation, slot 0)."""
        self._send("PUT %s %d %d" % (kind, slot, len(data)))
        line = self._reply(("READY", "ERR"))
        if line.startswith("ERR"):
            raise LinkError(line[4:])
        if kind == "I":
            self.ser.write(data)
            self.ser.flush()
        else:
            chunk = 1024
            for at in range(0, len(data), chunk):
                self.ser.write(data[at:at + chunk])
                self.ser.flush()
                ack = self._reply(("K", "ERR"), timeout=6)
                if ack.startswith("ERR"):
                    raise LinkError(ack[4:])
                if progress:
                    progress(100.0 * min(len(data), at + chunk) / len(data))
        self._ok(self._reply(timeout=15))

    def diag(self):
        """{'bat': mV, 'usb': 0/1, 'enc': count, ...} from firmware 0.4+ (empty if older)."""
        self._send("DIAG")
        line = self._reply()
        if line.startswith("ERR"):
            return {}
        return {k: int(v) for k, v in (p.split("=") for p in self._ok(line).split())}

    def delete(self, kind, slot):
        self._send("DEL %s %d" % (kind, slot))
        self._ok(self._reply())


def _rgb565_be(img):
    """PIL RGB image -> big-endian RGB565 bytes (the Dial's screen format)."""
    out = bytearray()
    for r, g, b in img.getdata():
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out += bytes((v >> 8, v & 0xFF))
    return bytes(out)


def make_background(path, darken=0.45, zoom=1.0):
    """Crop the middle square, fit the round screen, darken so numbers stay readable.
    Returns (bytes for the Dial, PIL preview image)."""
    from PIL import Image, ImageEnhance, ImageOps
    img = Image.open(path)
    img = ImageOps.exif_transpose(img).convert("RGB")
    side = int(min(img.size) / max(1.0, zoom))
    left, top = (img.width - side) // 2, (img.height - side) // 2
    img = img.crop((left, top, left + side, top + side)).resize((BG_PX, BG_PX), Image.LANCZOS)
    img = ImageEnhance.Brightness(img).enhance(max(0.1, 1.0 - darken))
    return _rgb565_be(img), img


def make_icon(path):
    """Fit any picture into a 20x20 icon; transparent areas stay see-through.
    Returns (bytes for the Dial, PIL preview RGBA image)."""
    from PIL import Image, ImageOps
    img = ImageOps.exif_transpose(Image.open(path)).convert("RGBA")
    bbox = img.getbbox()            # trim empty borders so the art fills the icon
    if bbox:
        img = img.crop(bbox)
    img.thumbnail((ICON_PX, ICON_PX), Image.LANCZOS)
    canvas = Image.new("RGBA", (ICON_PX, ICON_PX), (0, 0, 0, 0))
    canvas.paste(img, ((ICON_PX - img.width) // 2, (ICON_PX - img.height) // 2), img)
    out = bytearray()
    for r, g, b, a in canvas.getdata():
        if a < 128:
            v = TRANSPARENT
        else:
            v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
            if v == TRANSPARENT:
                v ^= 0x0020          # nudge a real magenta off the see-through color
        out += bytes((v >> 8, v & 0xFF))
    return bytes(out), canvas


# ---------------------------------------------------------------- startup animation
ANIM_PX = 360
ANIM_MAGIC = 0x4147544D          # "MTGA", matches the firmware's assets::ANIM_MAGIC
ANIM_MAX_SECONDS = 8.0
ANIM_MAX_FPS = 20
ANIM_STILL_MS = 2000             # how long a single picture stays up


def _anim_frames(path, max_seconds):
    """[(PIL RGB image, duration_ms)] from a GIF / animated WebP / still picture."""
    from PIL import Image, ImageOps, ImageSequence
    img = Image.open(path)
    out, total = [], 0
    for fr in ImageSequence.Iterator(img):
        dur = int(fr.info.get("duration", img.info.get("duration", 100)) or 100)
        dur = max(20, dur)
        rgba = fr.convert("RGBA")
        flat = Image.new("RGB", rgba.size, (0, 0, 0))
        flat.paste(rgba, (0, 0), rgba)
        out.append((ImageOps.exif_transpose(flat), dur))
        total += dur
        if total >= max_seconds * 1000:
            break
    return out


def _fit_round(img, zoom=1.0):
    """Middle square, sized for the knob, black outside the round screen (smaller files)."""
    from PIL import Image, ImageDraw
    side = int(min(img.size) / max(1.0, zoom))
    left, top = (img.width - side) // 2, (img.height - side) // 2
    sq = img.crop((left, top, left + side, top + side)).resize((ANIM_PX, ANIM_PX), Image.LANCZOS)
    mask = Image.new("L", sq.size, 0)
    ImageDraw.Draw(mask).ellipse((0, 0, ANIM_PX - 1, ANIM_PX - 1), fill=255)
    out = Image.new("RGB", sq.size, (0, 0, 0))
    out.paste(sq, (0, 0), mask)
    return out


def _resample(frames, fps):
    """Evenly timed frames at `fps` from frames with their own durations."""
    step = 1000.0 / fps
    total = sum(d for _, d in frames)
    out, t, i, acc = [], 0.0, 0, frames[0][1]
    while t < total:
        while t >= acc and i < len(frames) - 1:
            i += 1
            acc += frames[i][1]
        out.append(frames[i][0])
        t += step
    return out or [frames[0][0]]


def build_animation_blob(images, frame_ms, hold_ms, quality):
    """The firmware's format: header, frame offsets, then one baseline JPEG per frame."""
    import struct
    jpgs = []
    for im in images:
        b = io.BytesIO()
        im.save(b, "JPEG", quality=quality, optimize=True, progressive=False)
        jpgs.append(b.getvalue())
    n = len(jpgs)
    head = 20 + 4 * (n + 1)
    offs, at = [], head
    for j in jpgs:
        offs.append(at)
        at += len(j)
    offs.append(at)
    blob = struct.pack("<IHHHHHHI", ANIM_MAGIC, 1, n, frame_ms, hold_ms, ANIM_PX, ANIM_PX, at)
    blob += struct.pack("<%dI" % (n + 1), *offs) + b"".join(jpgs)
    return blob


def make_animation(path, max_bytes, zoom=1.0, max_seconds=ANIM_MAX_SECONDS):
    """Any GIF / picture -> (blob for the knob, [PIL frames for a preview], info dict).
    Shrinks quality, then frame rate, until it fits in max_bytes."""
    if max_bytes <= 0:
        raise ValueError("This device has no room for a startup animation.")
    src = _anim_frames(path, max_seconds)
    if not src:
        raise ValueError("No pictures found in that file.")
    if len(src) == 1:
        frames = [_fit_round(src[0][0], zoom)]
        fps, frame_ms, hold_ms = 0, ANIM_STILL_MS, ANIM_STILL_MS
    else:
        avg = sum(d for _, d in src) / len(src)
        fps = max(5, min(ANIM_MAX_FPS, int(round(1000.0 / avg))))
        fitted = [(_fit_round(im, zoom), d) for im, d in src]
        frames = _resample(fitted, fps)
        frame_ms, hold_ms = int(round(1000.0 / fps)), 500
    quality = 85
    while True:
        blob = build_animation_blob(frames, frame_ms, hold_ms, quality)
        if len(blob) <= max_bytes:
            break
        if quality > 45:
            quality -= 10
        elif fps > 5 and len(frames) > 1:        # still too big: drop every other frame
            frames = frames[::2]
            fps = max(1, fps // 2)
            frame_ms *= 2
            quality = 75
        else:
            raise ValueError("That animation is too big for the device even at low quality. "
                             "Try a shorter clip.")
    seconds = (len(frames) - 1) * frame_ms / 1000.0 + hold_ms / 1000.0
    info = {"frames": len(frames), "fps": fps, "seconds": seconds, "bytes": len(blob),
            "quality": quality, "frame_ms": frame_ms}
    return blob, frames, info


# ---------------------------------------------------------------- game history log
HIST_FIELDS = ["dial", "game", "result", "you_won", "winner", "rounds", "players", "minutes",
               "start_life", "final_life", "life_over_game", "first_seen"]


def _hist_key(r):
    # the Dial only numbers games, and the number can restart, so match on the details too
    return "|".join(str(r.get(k, "")) for k in ("dial", "game", "result", "winner", "rounds", "minutes", "final_life"))


def history_rows(h):
    """Dial's HIST json -> flat rows, oldest first."""
    rows = []
    for r in reversed(h.get("recs", [])):
        rows.append({
            "dial": h.get("name") or h.get("dial", ""),
            "game": r.get("gameNo"), "result": r.get("result"), "you_won": "yes" if r.get("youWon") else "no",
            "winner": r.get("winner", ""), "rounds": r.get("rounds"), "players": r.get("players"),
            "minutes": r.get("minutes"), "start_life": r.get("startLife"), "final_life": r.get("finalLife"),
            "life_over_game": " ".join(str(x) for x in r.get("life", [])),
        })
    return rows


def history_log_path(h):
    d = os.path.join(data_dir(), "history")
    os.makedirs(d, exist_ok=True)
    mac = re.sub(r"[^0-9A-Fa-f]", "", h.get("dial", "")) or "unknown"
    return os.path.join(d, "dial-%s.json" % mac.upper())


def merge_history_log(h):
    """Adds games the PC hasn't seen to a running log for this Dial. Returns (all rows, new count)."""
    import datetime
    path = history_log_path(h)
    try:
        with open(path) as f:
            log = json.load(f)
    except (OSError, ValueError):
        log = []
    seen = {_hist_key(r) for r in log}
    now = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
    added = 0
    for r in history_rows(h):
        if _hist_key(r) not in seen:
            r["first_seen"] = now
            log.append(r)
            seen.add(_hist_key(r))
            added += 1
    with open(path, "w") as f:
        json.dump(log, f, indent=1)
    return log, added


def write_history_csv(rows, path):
    import csv
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=HIST_FIELDS, extrasaction="ignore")
        w.writeheader()
        for r in rows:
            w.writerow(r)
