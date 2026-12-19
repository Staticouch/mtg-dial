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
            "4. Click Flash again. Unplug and replug when it finishes."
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
