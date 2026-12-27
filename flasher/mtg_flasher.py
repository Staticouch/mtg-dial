"""MTG Dial Flasher - a small window for installing MTG Dial firmware over USB."""
import json
import os
import queue
import threading
import tkinter as tk
import webbrowser
from tkinter import filedialog, messagebox, ttk

import flasher_core as core
import fontpack

PAD = 8
FONT_CUSTOM = 64      # font ids from here on are the user's own (same as in the firmware)


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("%s %s" % (core.APP_NAME, core.APP_VERSION))
        self.minsize(640, 720)
        self.cfg = core.load_config()
        self.q = queue.Queue()          # worker thread -> GUI
        self.busy = False
        self.packages = []
        self.chosen_file = None         # Package picked with "Choose file..."
        self.release = None             # latest GitHub release info

        self.board_var = tk.StringVar(value="m5dial")
        self.port_var = tk.StringVar()
        self.fw_var = tk.StringVar()
        self.erase_var = tk.BooleanVar(value=False)
        self.status_var = tk.StringVar(value="Plug in your Dial with a USB-C data cable.")

        self._build()
        self.refresh_ports()
        self.refresh_firmware()
        self.after(100, self._pump)
        self.after(1500, self._auto_ports)
        if self.cfg.get("github_repo") and self.cfg.get("check_on_start", True):
            self.after(300, lambda: self.check_updates(quiet=True))

    # ------------------------------------------------------------ layout
    def _build(self):
        outer = ttk.Frame(self, padding=PAD * 2)
        outer.pack(fill="both", expand=True)
        outer.columnconfigure(1, weight=1)
        outer.rowconfigure(3, weight=1)

        ttk.Label(outer, text="MTG Dial Flasher", font=("Segoe UI", 16, "bold")).grid(
            row=0, column=0, columnspan=3, sticky="w", pady=(0, PAD))

        ttk.Label(outer, text="Device").grid(row=1, column=0, sticky="w", pady=PAD / 2)
        self.board_box = ttk.Combobox(outer, state="readonly",
                                      values=[b["label"] for b in core.BOARDS.values()])
        self.board_box.current(0)
        self.board_box.bind("<<ComboboxSelected>>", self._on_board)
        self.board_box.grid(row=1, column=1, sticky="ew", padx=PAD)

        ttk.Label(outer, text="USB port").grid(row=2, column=0, sticky="w", pady=PAD / 2)
        self.port_box = ttk.Combobox(outer, state="readonly", textvariable=self.port_var)
        self.port_box.grid(row=2, column=1, sticky="ew", padx=PAD)
        ttk.Button(outer, text="Refresh", command=self.refresh_ports).grid(row=2, column=2, sticky="ew")

        self.tabs = ttk.Notebook(outer)
        self.tabs.grid(row=3, column=0, columnspan=3, sticky="nsew", pady=(PAD, 0))
        root = ttk.Frame(self.tabs, padding=PAD)
        self.tabs.add(root, text="  Flash  ")
        self.custom = CustomizeTab(self.tabs, self)
        self.tabs.add(self.custom, text="  Customize  ")
        root.columnconfigure(1, weight=1)

        ttk.Label(root, text="Firmware").grid(row=3, column=0, sticky="w", pady=PAD / 2)
        self.fw_box = ttk.Combobox(root, state="readonly", textvariable=self.fw_var)
        self.fw_box.grid(row=3, column=1, sticky="ew", padx=PAD)
        ttk.Button(root, text="Choose file...", command=self.choose_file).grid(row=3, column=2, sticky="ew")

        upd = ttk.Frame(root)
        upd.grid(row=4, column=0, columnspan=3, sticky="ew", pady=(PAD / 2, PAD))
        upd.columnconfigure(0, weight=1)
        self.update_label = ttk.Label(upd, text="", foreground="#2a6")
        self.update_label.grid(row=0, column=0, sticky="w")
        self.download_btn = ttk.Button(upd, text="Download update", command=self.download_update)
        ttk.Button(upd, text="Check for updates", command=self.check_updates).grid(row=0, column=2, padx=(PAD, 0))
        ttk.Button(upd, text="Settings", command=self.settings).grid(row=0, column=3, padx=(PAD, 0))

        ttk.Checkbutton(root, variable=self.erase_var,
                        text="Erase everything first (resets settings, names, history and images)").grid(
            row=5, column=0, columnspan=3, sticky="w")

        self.flash_btn = ttk.Button(root, text="Flash", command=self.start_flash)
        self.flash_btn.grid(row=6, column=0, columnspan=3, sticky="ew", pady=PAD, ipady=6)

        self.bar = ttk.Progressbar(root, maximum=100)
        self.bar.grid(row=7, column=0, columnspan=3, sticky="ew")
        ttk.Label(root, textvariable=self.status_var, wraplength=560).grid(
            row=8, column=0, columnspan=3, sticky="w", pady=(PAD / 2, PAD))

        logf = ttk.LabelFrame(root, text="Details")
        logf.grid(row=9, column=0, columnspan=3, sticky="nsew")
        root.rowconfigure(9, weight=1)
        self.log = tk.Text(logf, height=10, wrap="word", state="disabled",
                           font=("Consolas", 9), background="#111", foreground="#ccc")
        sb = ttk.Scrollbar(logf, command=self.log.yview)
        self.log.configure(yscrollcommand=sb.set)
        self.log.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")

    # ------------------------------------------------------------ helpers
    def board(self):
        return list(core.BOARDS)[self.board_box.current()]

    def write_log(self, line):
        self.log.configure(state="normal")
        self.log.insert("end", line + "\n")
        self.log.see("end")
        self.log.configure(state="disabled")

    def set_busy(self, busy):
        self.busy = busy
        self.flash_btn.configure(state="disabled" if busy else "normal",
                                 text="Working..." if busy else "Flash")

    def _pump(self):
        try:
            while True:
                kind, *rest = self.q.get_nowait()
                if kind == "log":
                    self.write_log(rest[0])
                elif kind == "status":
                    self.status_var.set(rest[0])
                elif kind == "progress":
                    self.bar["value"] = rest[0]
                elif kind == "call":
                    rest[0]()
        except queue.Empty:
            pass
        self.after(80, self._pump)

    def run_bg(self, fn):
        threading.Thread(target=fn, daemon=True).start()

    # ------------------------------------------------------------ ports
    def refresh_ports(self):
        self.ports = core.list_ports()
        labels = ["%s  -  %s" % (d, desc) for d, desc, _ in self.ports]
        self.port_box["values"] = labels or ["No USB devices found"]
        current = self.port_var.get().split("  -  ")[0]
        idx = next((i for i, (d, _, _) in enumerate(self.ports) if d == current), None)
        if idx is None:
            idx = next((i for i, (_, _, esp) in enumerate(self.ports) if esp), 0 if self.ports else None)
        if idx is not None:
            self.port_box.current(idx)
        else:
            self.port_var.set("No USB devices found")

    def _auto_ports(self):
        """Quietly pick up a newly plugged-in board."""
        if not self.busy:
            before = [d for d, _, _ in self.ports]
            now = core.list_ports()
            if [d for d, _, _ in now] != before:
                self.refresh_ports()
        self.after(1500, self._auto_ports)

    def selected_port(self):
        i = self.port_box.current()
        return self.ports[i][0] if 0 <= i < len(self.ports) else None

    # ------------------------------------------------------------ firmware list
    def _on_board(self, _=None):
        self.chosen_file = None
        self.refresh_firmware()
        self._show_release()

    def refresh_firmware(self, prefer=None):
        self.packages = [p for p in core.find_packages() if p.board == self.board()]
        if self.chosen_file and self.chosen_file.board in (self.board(), ""):
            self.packages.append(self.chosen_file)
        self.packages.sort(key=lambda p: core.parse_version(p.version), reverse=True)
        self.fw_box["values"] = [p.label() for p in self.packages] or ["No firmware for this device yet"]
        if self.packages:
            idx = self.packages.index(prefer) if prefer in self.packages else 0
            self.fw_box.current(idx)
        else:
            self.fw_var.set("No firmware for this device yet")

    def selected_package(self):
        i = self.fw_box.current()
        return self.packages[i] if 0 <= i < len(self.packages) else None

    def choose_file(self):
        path = filedialog.askopenfilename(title="Choose a firmware package",
                                          filetypes=[("MTG Dial firmware", "*.zip"), ("All files", "*.*")])
        if not path:
            return
        try:
            pkg = core.Package(path, "file")
        except core.FirmwareError as e:
            messagebox.showerror(core.APP_NAME, str(e))
            return
        if pkg.board and pkg.board != self.board():
            label = core.BOARDS.get(pkg.board, {}).get("label", pkg.board)
            if not messagebox.askyesno(core.APP_NAME, "That file is for %s, not the selected device.\n"
                                       "Switch the device to %s?" % (label, label)):
                return
            if pkg.board in core.BOARDS:
                self.board_box.current(list(core.BOARDS).index(pkg.board))
        self.chosen_file = pkg
        self.refresh_firmware(prefer=pkg)

    # ------------------------------------------------------------ updates
    def check_updates(self, quiet=False):
        repo = self.cfg.get("github_repo", "")
        if not repo:
            if not quiet:
                messagebox.showinfo(core.APP_NAME, "Set your GitHub repo (owner/name) in Settings first.")
            return
        self.status_var.set("Checking GitHub for updates...")

        def work():
            try:
                rel = core.latest_release(repo)
            except core.FirmwareError as e:
                self.q.put(("status", str(e) if not quiet else "Couldn't check for updates."))
                return
            self.q.put(("call", lambda: self._got_release(rel, quiet)))
        self.run_bg(work)

    def _got_release(self, rel, quiet):
        self.release = rel
        self._show_release()
        if not quiet and not self.download_btn.winfo_ismapped():
            self.status_var.set("You have the latest firmware (%s)." % rel["tag"])

    def _show_release(self):
        self.download_btn.grid_remove()
        self.update_label.configure(text="")
        rel = self.release
        if not rel:
            return
        name, _ = core.release_asset_for(rel, self.board())
        if not name:
            return
        have = core.newest_for_board(core.find_packages(), self.board())
        if have is None or core.parse_version(rel["tag"]) > core.parse_version(have.version):
            self.update_label.configure(text="Update available: %s" % rel["tag"])
            self.download_btn.grid(row=0, column=1)
            self.status_var.set("Firmware %s is available on GitHub." % rel["tag"])

    def download_update(self):
        if self.busy or not self.release:
            return
        rel, board = self.release, self.board()
        if rel.get("notes") and not messagebox.askokcancel(
                "Firmware %s" % rel["tag"], rel["notes"][:1500] + "\n\nDownload this update?"):
            return
        self.set_busy(True)
        self.status_var.set("Downloading %s..." % rel["tag"])

        def work():
            try:
                pkg = core.download_package(rel, board, progress=lambda p: self.q.put(("progress", p)))
            except core.FirmwareError as e:
                self.q.put(("status", str(e)))
                self.q.put(("call", lambda: self.set_busy(False)))
                return

            def done():
                self.set_busy(False)
                self.bar["value"] = 0
                self.refresh_firmware()
                match = next((p for p in self.packages if os.path.samefile(p.path, pkg.path)), None)
                self.refresh_firmware(prefer=match)
                self._show_release()
                self.status_var.set("Downloaded %s. Click Flash to install it." % rel["tag"])
            self.q.put(("call", done))
        self.run_bg(work)

    def settings(self):
        win = tk.Toplevel(self)
        win.title("Settings")
        win.transient(self)
        win.resizable(False, False)
        f = ttk.Frame(win, padding=PAD * 2)
        f.pack(fill="both")
        ttk.Label(f, text="GitHub repo for updates (owner/name):").grid(row=0, column=0, sticky="w")
        repo = tk.StringVar(value=self.cfg.get("github_repo", ""))
        ttk.Entry(f, textvariable=repo, width=40).grid(row=1, column=0, sticky="ew", pady=(2, PAD))
        auto = tk.BooleanVar(value=self.cfg.get("check_on_start", True))
        ttk.Checkbutton(f, text="Check for updates when the program opens", variable=auto).grid(
            row=2, column=0, sticky="w")
        ttk.Label(f, text="Downloads are kept in:\n%s" % os.path.join(core.data_dir(), "downloads"),
                  foreground="#777").grid(row=3, column=0, sticky="w", pady=PAD)

        def save():
            self.cfg["github_repo"] = repo.get().strip().removeprefix("https://github.com/").strip("/")
            self.cfg["check_on_start"] = auto.get()
            core.save_config(self.cfg)
            win.destroy()
            if self.cfg["github_repo"]:
                self.check_updates()
        b = ttk.Frame(f)
        b.grid(row=4, column=0, sticky="e")
        ttk.Button(b, text="Open downloads folder",
                   command=lambda: webbrowser.open(os.path.join(core.data_dir(), "downloads"))).pack(
            side="left", padx=(0, PAD))
        ttk.Button(b, text="Save", command=save).pack(side="left")

    # ------------------------------------------------------------ flashing
    def start_flash(self):
        if self.busy:
            return
        pkg, port = self.selected_package(), self.selected_port()
        if not pkg:
            messagebox.showwarning(core.APP_NAME, "There's no firmware for this device yet. "
                                   "Choose a firmware file or check for updates.")
            return
        if not port:
            messagebox.showwarning(core.APP_NAME, "No USB port found. Plug in the device with a "
                                   "USB-C data cable (some cables only charge) and click Refresh.")
            return
        if self.erase_var.get() and not messagebox.askyesno(
                core.APP_NAME, "Erase everything on the device first?\n\n"
                "This wipes your settings, player names and game history."):
            return
        self.custom.disconnect()
        self.set_busy(True)
        self.bar["value"] = 0
        self.write_log("---- Flashing %s %s to %s ----" % (core.BOARDS[self.board()]["label"], pkg.version, port))
        self.status_var.set("Connecting to the device...")
        board, erase = self.board(), self.erase_var.get()

        def progress(pct, part, n):
            self.q.put(("progress", pct))
            self.q.put(("status", "Writing part %d of %d... %d%%" % (part, n, pct)))

        def work():
            try:
                core.flash(pkg, port, erase=erase,
                           on_log=lambda l: self.q.put(("log", l)), on_progress=progress)
            except core.FirmwareError as e:
                self.q.put(("call", lambda: self._flash_failed(str(e), board)))
                return
            self.q.put(("call", self._flash_done))
        self.run_bg(work)

    def _flash_done(self):
        self.set_busy(False)
        self.bar["value"] = 100
        self.status_var.set("Done! The device is restarting. If it was in download mode, unplug it and plug it back in.")
        self.write_log("---- Finished ----")

    def _flash_failed(self, msg, board):
        self.set_busy(False)
        kind, _, text = msg.partition("|") if "|" in msg else ("", "", msg)
        self.status_var.set("Flashing failed. See below.")
        self.write_log("ERROR: " + text)
        if kind in ("CONNECT", "PORT"):
            help_text = core.BOARDS[board]["download_help"]
            first = text.split(" (")[0]
            messagebox.showerror(core.APP_NAME, "%s\n\n%s" % (first, help_text))
        else:
            messagebox.showerror(core.APP_NAME, text)


class CustomizeTab(ttk.Frame):
    """Settings and images for a Dial that's already running MTG Dial firmware (0.3+)."""

    MODES = ["Solo", "Table", "Pod", "Watch"]
    TURNS = ["Count up", "1 min", "2 min", "3 min", "5 min", "10 min"]
    IDLES = ["Off", "15 min", "30 min", "60 min"]

    def __init__(self, parent, app):
        super().__init__(parent, padding=PAD)
        self.app = app
        self.link = None
        self.state = {}
        self.info = {"icons": 0, "bgs": 0, "nbg": 0}
        self.bg_data = None
        self.icon_data = None
        self._previews = {}
        self.status = tk.StringVar(value="Plug in a Dial running MTG Dial firmware 0.3 or newer, then click Connect.")
        self._build()
        self._set_enabled(False)

    # ---------------------------------------------------------------- layout
    def _build(self):
        self.columnconfigure(0, weight=1)
        top = ttk.Frame(self)
        top.grid(row=0, column=0, sticky="ew")
        top.columnconfigure(1, weight=1)
        self.connect_btn = ttk.Button(top, text="Connect", command=self.connect)
        self.connect_btn.grid(row=0, column=0)
        ttk.Label(top, textvariable=self.status, wraplength=470).grid(row=0, column=1, sticky="w", padx=PAD)

        self.sub = ttk.Notebook(self)
        self.sub.grid(row=1, column=0, sticky="nsew", pady=(PAD, 0))
        self.rowconfigure(1, weight=1)

        # Settings
        st = ttk.Frame(self.sub, padding=PAD)
        self.sub.add(st, text="Settings")
        st.columnconfigure(1, weight=1)
        self.v = {}
        rows = [
            ("name", "Name (8 letters, blank = color)", "entry"),
            ("seat", "Color", core.SEAT_NAMES),
            ("partner", "Partner commanders", "check"),
            ("startLife", "Starting life", ["20", "30", "40"]),
            ("mode", "Mode", self.MODES),
            ("pod", "Pod code (1-99)", "spin99"),
            ("opps", "Opponents (Solo/Table)", "spin5"),
            ("turn", "Turn timer", self.TURNS),
            ("view", "Life view", ["Classic", "Ring"]),
            ("font", "Font", ["Classic"]),
            ("bright", "Brightness", "scale"),
            ("sound", "Sound (haptics on the knob)", "check"),
            ("idle", "Auto sleep", self.IDLES),
            ("bg", "Life background", ["None"]),
            ("wssid", "Home Wi-Fi name", "entry"),
            ("repo", "GitHub repo (owner/name)", "entry"),
        ]
        self.widgets = []
        for r, (key, label, kind) in enumerate(rows):
            ttk.Label(st, text=label).grid(row=r, column=0, sticky="w", pady=2)
            if kind in ("entry", "password"):
                var = tk.StringVar()
                w = ttk.Entry(st, textvariable=var, show="*" if kind == "password" else "")
            elif kind == "check":
                var = tk.BooleanVar()
                w = ttk.Checkbutton(st, variable=var)
            elif kind in ("spin99", "spin5"):
                var = tk.StringVar(value="1")
                w = ttk.Spinbox(st, from_=1, to=99 if kind == "spin99" else 5, textvariable=var, width=6)
            elif kind == "scale":
                var = tk.IntVar(value=160)
                w = ttk.Scale(st, from_=16, to=255, variable=var, orient="horizontal")
            else:
                var = tk.StringVar()
                w = ttk.Combobox(st, state="readonly", values=kind)
                w.configure(textvariable=var)
            w.grid(row=r, column=1, sticky="ew" if kind not in ("check", "spin99", "spin5") else "w", padx=(PAD, 0))
            self.v[key] = var
            self.widgets.append(w)
            if key == "bg":
                self.bg_combo = w
            elif key == "font":
                self.font_combo = w
        ttk.Label(st, foreground="#777", wraplength=520,
                  text="Your Wi-Fi password is never saved on the Dial. You type it on the Dial's Wi-Fi page "
                       "each time you update over Wi-Fi.").grid(row=len(rows), column=0, columnspan=2, sticky="w",
                                                                pady=(PAD / 2, 0))
        btns = ttk.Frame(st)
        btns.grid(row=len(rows) + 1, column=0, columnspan=2, sticky="e", pady=(PAD, 0))
        b1 = ttk.Button(btns, text="Read from Dial", command=self.read_settings)
        b1.pack(side="left", padx=(0, PAD))
        b2 = ttk.Button(btns, text="Save to Dial", command=self.save_settings)
        b2.pack(side="left")
        self.widgets += [b1, b2]

        # Backgrounds
        bgf = ttk.Frame(self.sub, padding=PAD)
        self.sub.add(bgf, text="Background")
        bgf.columnconfigure(1, weight=1)
        ttk.Label(bgf, text="Slot").grid(row=0, column=0, sticky="w")
        self.bg_slot = ttk.Combobox(bgf, state="readonly", width=24)
        self.bg_slot.grid(row=0, column=1, sticky="w", padx=PAD)
        b = ttk.Button(bgf, text="Choose image...", command=self.choose_bg)
        b.grid(row=1, column=0, columnspan=2, sticky="w", pady=PAD)
        self.widgets.append(b)
        ttk.Label(bgf, text="Darken").grid(row=2, column=0, sticky="w")
        self.darken = tk.DoubleVar(value=0.45)
        ttk.Scale(bgf, from_=0.0, to=0.85, variable=self.darken, command=lambda _: self._redo_bg()).grid(
            row=2, column=1, sticky="ew", padx=PAD)
        ttk.Label(bgf, text="Zoom").grid(row=3, column=0, sticky="w")
        self.zoom = tk.DoubleVar(value=1.0)
        ttk.Scale(bgf, from_=1.0, to=2.5, variable=self.zoom, command=lambda _: self._redo_bg()).grid(
            row=3, column=1, sticky="ew", padx=PAD)
        self.bg_preview = tk.Canvas(bgf, width=240, height=240, background="#222", highlightthickness=0)
        self.bg_preview.grid(row=4, column=0, columnspan=2, pady=PAD)
        bb = ttk.Frame(bgf)
        bb.grid(row=5, column=0, columnspan=2)
        for text, cmd in (("Send to Dial", self.send_bg), ("Remove from Dial", self.remove_bg),
                          ("Show on Life page", self.use_bg)):
            w = ttk.Button(bb, text=text, command=cmd)
            w.pack(side="left", padx=PAD / 2)
            self.widgets.append(w)
        self.bg_bar = ttk.Progressbar(bgf, maximum=100)
        self.bg_bar.grid(row=6, column=0, columnspan=2, sticky="ew", pady=(PAD, 0))
        ttk.Label(bgf, foreground="#777", wraplength=520,
                  text="The middle square of your picture is used, darkened so life totals stay readable. "
                       "The round screen cuts off the corners.").grid(row=7, column=0, columnspan=2, sticky="w")
        self.bg_src = None

        # Icons
        icf = ttk.Frame(self.sub, padding=PAD)
        self.sub.add(icf, text="Icons")
        icf.columnconfigure(0, weight=1)
        self.icon_tree = ttk.Treeview(icf, columns=("state",), height=16, selectmode="browse")
        self.icon_tree.heading("#0", text="Icon")
        self.icon_tree.heading("state", text="On the Dial")
        self.icon_tree.column("state", width=160)
        self.icon_slots = list(enumerate(core.ICON_SLOTS))
        self._fill_icon_tree()
        self.icon_tree.grid(row=0, column=0, rowspan=4, sticky="nsew")
        side = ttk.Frame(icf)
        side.grid(row=0, column=1, sticky="n", padx=(PAD, 0))
        self.icon_preview = tk.Canvas(side, width=80, height=80, background="#000", highlightthickness=0)
        self.icon_preview.pack(pady=(0, PAD))
        for text, cmd in (("Choose image...", self.choose_icon), ("Send to Dial", self.send_icon),
                          ("Use built-in", self.remove_icon)):
            w = ttk.Button(side, text=text, command=cmd)
            w.pack(fill="x", pady=2)
            self.widgets.append(w)
        ttk.Label(icf, foreground="#777", wraplength=520,
                  text="Icons are shrunk to 20x20 pixels; transparent PNGs work best. Counter icons replace "
                       "the letter in the pills on the Life page.").grid(row=4, column=0, columnspan=2, sticky="w",
                                                                          pady=(PAD, 0))
        self.icon_tree.bind("<<TreeviewSelect>>", lambda _: self._clear_icon())

        # Fonts
        ff = ttk.Frame(self.sub, padding=PAD)
        self.sub.add(ff, text="Fonts")
        ff.columnconfigure(1, weight=1)
        self.font_state = ttk.Label(ff, wraplength=520)
        self.font_state.grid(row=0, column=0, columnspan=2, sticky="w")
        ttk.Label(ff, text="Slot").grid(row=1, column=0, sticky="w", pady=(PAD, 0))
        self.font_slot = ttk.Combobox(ff, state="readonly", width=30)
        self.font_slot.grid(row=1, column=1, sticky="w", padx=PAD, pady=(PAD, 0))
        fc = ttk.Frame(ff)
        fc.grid(row=2, column=0, columnspan=2, sticky="w", pady=PAD)
        ttk.Button(fc, text="Choose font file...", command=self.choose_font).pack(side="left")
        self.font_info = ttk.Label(fc, text="")
        self.font_info.pack(side="left", padx=PAD)
        ttk.Label(ff, text="Size").grid(row=3, column=0, sticky="w")
        self.font_size = tk.DoubleVar(value=1.0)
        ttk.Scale(ff, from_=0.8, to=1.1, variable=self.font_size,
                  command=lambda _: self._schedule_font_redo()).grid(row=3, column=1, sticky="ew", padx=PAD)
        ttk.Label(ff, text="Boldness").grid(row=4, column=0, sticky="w")
        self.font_weight = tk.DoubleVar(value=700)
        self.font_weight_scale = ttk.Scale(ff, from_=100, to=900, variable=self.font_weight, state="disabled",
                                           command=lambda _: self._schedule_font_redo())
        self.font_weight_scale.grid(row=4, column=1, sticky="ew", padx=PAD)
        self.font_preview = tk.Canvas(ff, width=240, height=240, background="#222", highlightthickness=0)
        self.font_preview.grid(row=5, column=0, columnspan=2, pady=PAD)
        fb = ttk.Frame(ff)
        fb.grid(row=6, column=0, columnspan=2)
        self.font_widgets = []
        for text, cmd in (("Send to device", self.send_font), ("Use this font", self.use_font),
                          ("Remove from device", self.remove_font)):
            w = ttk.Button(fb, text=text, command=cmd, state="disabled")
            w.pack(side="left", padx=PAD / 2)
            self.font_widgets.append(w)
        self.font_bar = ttk.Progressbar(ff, maximum=100)
        self.font_bar.grid(row=7, column=0, columnspan=2, sticky="ew", pady=(PAD, 0))
        ttk.Label(ff, foreground="#777", wraplength=520,
                  text="Works with TTF and OTF files. Boldness only moves for variable fonts; for others, pick the "
                       "bold file of the family. To switch fonts later, use Settings > Display > Font on the "
                       "device.").grid(row=8, column=0, columnspan=2, sticky="w")
        self.font_src = None
        self.font_blob = None
        self.font_range = None
        self.font_job = None

        # Startup animation (Waveshare knob)
        anf = ttk.Frame(self.sub, padding=PAD)
        self.sub.add(anf, text="Startup")
        anf.columnconfigure(1, weight=1)
        self.anim_state = ttk.Label(anf, text="Connect to see the startup animation.")
        self.anim_state.grid(row=0, column=0, columnspan=2, sticky="w")
        b = ttk.Button(anf, text="Choose GIF or picture...", command=self.choose_anim)
        b.grid(row=1, column=0, columnspan=2, sticky="w", pady=PAD)
        self.anim_widgets = [b]
        ttk.Label(anf, text="Zoom").grid(row=2, column=0, sticky="w")
        self.anim_zoom = tk.DoubleVar(value=1.0)
        ttk.Scale(anf, from_=1.0, to=2.5, variable=self.anim_zoom,
                  command=lambda _: self._schedule_anim_redo()).grid(row=2, column=1, sticky="ew", padx=PAD)
        self.anim_preview = tk.Canvas(anf, width=240, height=240, background="#222", highlightthickness=0)
        self.anim_preview.grid(row=3, column=0, columnspan=2, pady=PAD)
        self.anim_info = ttk.Label(anf, text="")
        self.anim_info.grid(row=4, column=0, columnspan=2)
        ab = ttk.Frame(anf)
        ab.grid(row=5, column=0, columnspan=2, pady=(PAD / 2, 0))
        for text, cmd in (("Send to device", self.send_anim), ("Remove (use built-in)", self.remove_anim)):
            w = ttk.Button(ab, text=text, command=cmd)
            w.pack(side="left", padx=PAD / 2)
            self.anim_widgets.append(w)
        self.anim_bar = ttk.Progressbar(anf, maximum=100)
        self.anim_bar.grid(row=6, column=0, columnspan=2, sticky="ew", pady=(PAD, 0))
        ttk.Label(anf, foreground="#777", wraplength=520,
                  text="Plays when the device turns on; a tap or a turn skips it. The middle square is used and "
                       "the round screen cuts off the corners. Clips are trimmed to 8 seconds. Have a video? "
                       "Convert it to a GIF first.").grid(row=7, column=0, columnspan=2, sticky="w")
        self.anim_src = None
        self.anim_blob = None
        self.anim_frames = []
        self.anim_tk = []
        self.anim_job = None
        self.anim_redo_job = None
        self.anim_ms = 100

        # History
        hf = ttk.Frame(self.sub, padding=PAD)
        self.sub.add(hf, text="History")
        hf.columnconfigure(0, weight=1)
        hf.rowconfigure(1, weight=1)
        self.hist_label = ttk.Label(hf, text="Click Read history to load the Dial's saved games.")
        self.hist_label.grid(row=0, column=0, sticky="w")
        cols = ("game", "result", "winner", "rounds", "minutes", "players", "life")
        self.hist_tree = ttk.Treeview(hf, columns=cols, show="headings", height=12)
        for c, t, w in (("game", "Game", 50), ("result", "Result", 70), ("winner", "Winner", 90),
                        ("rounds", "Rounds", 60), ("minutes", "Min", 50), ("players", "Players", 60),
                        ("life", "Your life", 80)):
            self.hist_tree.heading(c, text=t)
            self.hist_tree.column(c, width=w, anchor="center")
        self.hist_tree.grid(row=1, column=0, sticky="nsew", pady=PAD / 2)
        self.keep_log = tk.BooleanVar(value=True)
        ttk.Checkbutton(hf, variable=self.keep_log,
                        text="Keep a running log on this PC (adds new games each time you read)").grid(
            row=2, column=0, sticky="w")
        hb = ttk.Frame(hf)
        hb.grid(row=3, column=0, sticky="e", pady=(PAD / 2, 0))
        for text, cmd in (("Read history", self.read_history), ("Export CSV", lambda: self.export_history("csv")),
                          ("Export JSON", lambda: self.export_history("json")),
                          ("Open log folder", self.open_log_folder)):
            w = ttk.Button(hb, text=text, command=cmd)
            w.pack(side="left", padx=(PAD / 2, 0))
            if text != "Open log folder":
                self.widgets.append(w)
        self.hist_raw = None
        self.hist_rows = []

    def _fill_icon_tree(self):
        self.icon_tree.delete(*self.icon_tree.get_children())
        for slot, name in self.icon_slots:
            self.icon_tree.insert("", "end", iid=str(slot), text=name, values=("built-in",))

    def _set_enabled(self, on):
        anim_ok = on and self.info.get("anim", 0) > 0
        for w in getattr(self, "anim_widgets", []):
            w.configure(state="normal" if anim_ok else "disabled")
        for w in getattr(self, "font_widgets", []):
            w.configure(state="normal" if on and self.info.get("nfonts", 0) > 0 else "disabled")
        for w in self.widgets:
            try:
                w.configure(state=("readonly" if isinstance(w, ttk.Combobox) else "normal") if on else "disabled")
            except tk.TclError:
                pass

    # ---------------------------------------------------------------- connection
    def run(self, label, fn, done=None):
        """Run fn() in the background; show errors; call done(result) on the GUI thread."""
        if not self.link and fn.__name__ != "_open":
            return
        self.status.set(label)
        self._set_enabled(False)
        self.connect_btn.configure(state="disabled")

        def work():
            try:
                res = fn()
            except (core.LinkError, OSError, ValueError) as e:
                msg = str(e)
                self.app.q.put(("call", lambda: self._failed(msg)))
                return
            self.app.q.put(("call", lambda: self._finished(done, res)))
        self.app.run_bg(work)

    def _finished(self, done, res):
        self.connect_btn.configure(state="normal")
        self._set_enabled(self.link is not None)
        if done:
            done(res)

    def _failed(self, msg):
        self.connect_btn.configure(state="normal")
        self._set_enabled(self.link is not None)
        self.status.set(msg)
        messagebox.showerror(core.APP_NAME, msg)

    def connect(self):
        if self.link:
            self.disconnect()
            return
        port = self.app.selected_port()
        if not port:
            messagebox.showwarning(core.APP_NAME, "No USB port found. Plug in the Dial and click Refresh.")
            return

        def _open():
            link = core.DialLink(port)
            try:
                return link, link.get(), link.imginfo(), link.iconlist()
            except Exception:
                link.close()
                raise

        def done(res):
            self.link, self.state, self.info, self.icon_slots = res
            self._fill_icon_tree()
            self.connect_btn.configure(text="Disconnect")
            label = core.BOARDS.get(self.link.board, {}).get("label", self.link.board)
            self.status.set("Connected to %s, firmware %s." % (label, self.link.version))
            if self.link.board in core.BOARDS and self.link.board != self.app.board():   # match the Device box
                self.app.board_box.current(list(core.BOARDS).index(self.link.board))
                self.app._on_board()
            self._set_enabled(True)
            self._show_state()
            self._redo_font()          # the device decides the size and the room
        self.run("Connecting...", _open, done)

    def disconnect(self):
        if self.link:
            self.link.close()
            self.link = None
        self.connect_btn.configure(text="Connect")
        self._set_enabled(False)
        self._show_anim_state()
        self._show_font_state()
        self.status.set("Disconnected.")

    # ---------------------------------------------------------------- settings
    def _bg_choices(self):
        n, mask = self.info.get("nbg", 0), self.info.get("bgs", 0)
        return ["None"] + ["Background %d" % (i + 1) for i in range(n) if mask & (1 << i)]

    def _fonts(self):
        """[(id, name)] the device offers; just Classic on firmware before 0.5."""
        return [(int(i), n) for i, n in self.state.get("fonts", [])] or [(0, "Classic")]

    def _font_labels(self):
        """Names for the Settings list; the user's own say which slot they're in."""
        return ["%s (your font %d)" % (n, i - FONT_CUSTOM + 1) if i >= FONT_CUSTOM else n for i, n in self._fonts()]

    def _show_state(self):
        s = self.state
        v = self.v
        v["name"].set(s.get("name", ""))
        v["seat"].set(core.SEAT_NAMES[int(s.get("seat", 0)) % 6])
        v["partner"].set(bool(s.get("partner")))
        v["startLife"].set(str(s.get("startLife", 40)))
        v["mode"].set(self.MODES[int(s.get("mode", 0)) % 4])
        v["pod"].set(str(s.get("pod", 1)))
        v["opps"].set(str(s.get("opps", 3)))
        v["turn"].set(self.TURNS[int(s.get("turn", 0)) % 6])
        v["view"].set(["Classic", "Ring"][int(s.get("view", 0)) % 2])
        v["bright"].set(int(s.get("bright", 160)))
        v["sound"].set(bool(s.get("sound")))
        v["idle"].set(self.IDLES[int(s.get("idle", 2)) % 4])
        self.bg_combo["values"] = self._bg_choices()
        bg = int(s.get("bg", -1))
        v["bg"].set("Background %d" % (bg + 1) if bg >= 0 else "None")
        v["wssid"].set(s.get("wssid", ""))
        v["repo"].set(s.get("repo", ""))
        labels, ids = self._font_labels(), [i for i, _ in self._fonts()]
        self.font_combo["values"] = labels
        font = int(s.get("font", 0))
        v["font"].set(labels[ids.index(font)] if font in ids else labels[0])
        self._show_font_state()
        # image slots
        n, mask = self.info.get("nbg", 0), self.info.get("bgs", 0)
        self.bg_slot["values"] = ["Background %d  (%s)" % (i + 1, "loaded" if mask & (1 << i) else "empty")
                                  for i in range(n)]
        if n and self.bg_slot.current() < 0:
            free = next((i for i in range(n) if not mask & (1 << i)), 0)
            self.bg_slot.current(free)
        self._show_anim_state()
        imask = self.info.get("icons", 0)
        for slot, _ in self.icon_slots:
            if self.icon_tree.exists(str(slot)):
                self.icon_tree.set(str(slot), "state", "custom" if imask & (1 << slot) else "built-in")

    def read_settings(self):
        def fn():
            return self.link.get(), self.link.imginfo()

        def done(res):
            self.state, self.info = res
            self._show_state()
            self.status.set("Read settings from the Dial.")
        self.run("Reading...", fn, done)

    def _collect(self):
        v = self.v
        out = {
            "name": v["name"].get().strip()[:8],
            "seat": core.SEAT_NAMES.index(v["seat"].get()) if v["seat"].get() in core.SEAT_NAMES else 0,
            "partner": int(v["partner"].get()),
            "startLife": v["startLife"].get() or "40",
            "mode": self.MODES.index(v["mode"].get()) if v["mode"].get() in self.MODES else 0,
            "pod": v["pod"].get(),
            "opps": v["opps"].get(),
            "turn": self.TURNS.index(v["turn"].get()) if v["turn"].get() in self.TURNS else 0,
            "view": 1 if v["view"].get() == "Ring" else 0,
            "bright": int(v["bright"].get()),
            "sound": int(v["sound"].get()),
            "idle": self.IDLES.index(v["idle"].get()) if v["idle"].get() in self.IDLES else 2,
            "bg": int(v["bg"].get().split()[-1]) - 1 if v["bg"].get().startswith("Background") else -1,
            "wssid": v["wssid"].get(),
            "repo": v["repo"].get().strip(),
        }
        labels = self._font_labels()
        if self.state.get("fonts") and v["font"].get() in labels:
            out["font"] = self._fonts()[labels.index(v["font"].get())][0]
        return out

    def save_settings(self):
        values = self._collect()

        def fn():
            self.link.set(values)
            return self.link.get()

        def done(state):
            self.state = state
            self._show_state()
            self.status.set("Saved to the Dial.")
        self.run("Saving...", fn, done)

    # ---------------------------------------------------------------- history
    def read_history(self):
        def fn():
            return self.link.history()

        def done(h):
            self.hist_raw = h
            rows = core.history_rows(h)
            note = ""
            if self.keep_log.get():
                log, added = core.merge_history_log(h)
                rows = log
                note = "  %d new game%s added to the log (%d total)." % (added, "" if added == 1 else "s", len(log))
            self.hist_rows = rows
            self.hist_tree.delete(*self.hist_tree.get_children())
            for r in reversed(rows):
                self.hist_tree.insert("", "end", values=(r.get("game"), r.get("result"), r.get("winner") or "-",
                                                         r.get("rounds"), r.get("minutes"), r.get("players"),
                                                         "%s > %s" % (r.get("start_life"), r.get("final_life"))))
            self.hist_label.configure(text="Wins %s of %s on this Dial.%s" % (h.get("wins"), h.get("games"), note))
            self.status.set("Read %d game%s from the Dial." % (len(h.get("recs", [])),
                                                               "" if len(h.get("recs", [])) == 1 else "s"))
        self.run("Reading history...", fn, done)

    def export_history(self, kind):
        if not self.hist_rows:
            messagebox.showinfo(core.APP_NAME, "Click Read history first.")
            return
        path = filedialog.asksaveasfilename(
            title="Export game history", defaultextension="." + kind,
            initialfile="mtg-dial-history." + kind,
            filetypes=[("CSV (Excel, Google Sheets)", "*.csv")] if kind == "csv" else [("JSON", "*.json")])
        if not path:
            return
        try:
            if kind == "csv":
                core.write_history_csv(self.hist_rows, path)
            else:
                with open(path, "w") as f:
                    json.dump(self.hist_rows, f, indent=1)
        except OSError as e:
            messagebox.showerror(core.APP_NAME, "Couldn't save the file (%s)." % e)
            return
        self.status.set("Saved %d games to %s" % (len(self.hist_rows), os.path.basename(path)))

    def open_log_folder(self):
        d = os.path.join(core.data_dir(), "history")
        os.makedirs(d, exist_ok=True)
        webbrowser.open(d)

    # ---------------------------------------------------------------- backgrounds
    def choose_bg(self):
        path = filedialog.askopenfilename(title="Choose a background picture", filetypes=[
            ("Pictures", "*.png *.jpg *.jpeg *.webp *.bmp *.gif"), ("All files", "*.*")])
        if path:
            self.bg_src = path
            self._redo_bg()

    def _redo_bg(self):
        if not self.bg_src:
            return
        try:
            self.bg_data, img = core.make_background(self.bg_src, self.darken.get(), self.zoom.get())
        except Exception as e:
            messagebox.showerror(core.APP_NAME, "Couldn't open that picture (%s)." % e)
            self.bg_src = None
            return
        from PIL import Image, ImageDraw, ImageFont, ImageTk
        mask = Image.new("L", img.size, 0)
        ImageDraw.Draw(mask).ellipse((0, 0, 239, 239), fill=255)
        shown = Image.new("RGB", img.size, (34, 34, 34))
        shown.paste(img, (0, 0), mask)
        d = ImageDraw.Draw(shown)
        try:
            font = ImageFont.truetype("arialbd.ttf", 80)
        except OSError:
            try:
                font = ImageFont.truetype("DejaVuSans-Bold.ttf", 80)
            except OSError:
                font = ImageFont.load_default()
        d.text((120, 124), "40", fill="white", anchor="mm", font=font)
        self._previews["bg"] = ImageTk.PhotoImage(shown)
        self.bg_preview.delete("all")
        self.bg_preview.create_image(0, 0, anchor="nw", image=self._previews["bg"])

    def send_bg(self):
        slot = self.bg_slot.current()
        if slot < 0:
            return
        if not self.bg_data:
            messagebox.showinfo(core.APP_NAME, "Choose a picture first.")
            return
        data = self.bg_data
        self.bg_bar["value"] = 0

        def fn():
            self.link.put("B", slot, data, progress=lambda p: self.app.q.put(("call", lambda: self.bg_bar.configure(value=p))))
            return self.link.imginfo(), self.link.get()

        def done(res):
            self.info, self.state = res
            self._show_state()
            self.bg_slot.current(slot)
            self.status.set('Background %d saved. Click "Show on Life page" to use it.' % (slot + 1))
        self.run("Sending background %d..." % (slot + 1), fn, done)

    def remove_bg(self):
        slot = self.bg_slot.current()
        if slot < 0:
            return

        def fn():
            self.link.delete("B", slot)
            return self.link.imginfo(), self.link.get()

        def done(res):
            self.info, self.state = res
            self._show_state()
            self.bg_slot.current(slot)
            self.status.set("Background %d removed." % (slot + 1))
        self.run("Removing...", fn, done)

    def use_bg(self):
        slot = self.bg_slot.current()
        if slot < 0 or not self.info.get("bgs", 0) & (1 << slot):
            messagebox.showinfo(core.APP_NAME, "Send a picture to that slot first.")
            return

        def fn():
            self.link.set({"bg": slot})
            return self.link.get()

        def done(state):
            self.state = state
            self._show_state()
            self.status.set("Background %d is now on the Life page." % (slot + 1))
        self.run("Saving...", fn, done)

    # ---------------------------------------------------------------- fonts
    def _show_font_state(self):
        n, room = self.info.get("nfonts", 0), self.info.get("fontmax", 0)
        if not self.link:
            text = "Pick a font to preview it. Connect to send it to your device."
        elif n <= 0:
            text = "Your own fonts need firmware 0.5.0 or newer. Update this device first."
        else:
            text = "Room for %d font%s of your own, up to %d KB%s." % (
                n, "" if n == 1 else "s", room // 1024, "" if n == 1 else " each")
        self.font_state.configure(text=text)
        names = dict(self._fonts())
        at = self.font_slot.current()
        self.font_slot["values"] = ["Font %d  (%s)" % (i + 1, names.get(FONT_CUSTOM + i, "empty")) for i in range(n)]
        if n:
            free = next((i for i in range(n) if FONT_CUSTOM + i not in names), 0)
            self.font_slot.current(at if 0 <= at < n else free)
        else:
            self.font_slot.set("")

    def choose_font(self):
        path = filedialog.askopenfilename(title="Choose a font", filetypes=[
            ("Fonts", "*.ttf *.otf"), ("All files", "*.*")])
        if not path:
            return
        try:
            self.font_range = fontpack.weight_range(path)
        except ValueError as e:
            messagebox.showerror(core.APP_NAME, str(e))
            return
        self.font_src = path
        if self.font_range:
            lo, hi = self.font_range
            self.font_weight_scale.configure(from_=lo, to=hi, state="normal")
            self.font_weight.set(min(max(700, lo), hi))
        else:
            self.font_weight_scale.configure(state="disabled")
        self._redo_font()

    def _schedule_font_redo(self):
        if self.font_job:
            self.after_cancel(self.font_job)
        self.font_job = self.after(250, self._redo_font)

    def _font_scale(self):
        if self.link and self.info.get("fontscale"):
            return self.info["fontscale"]
        return 10 if self.app.board() == "m5dial" else 15

    def _redo_font(self):
        self.font_job = None
        self.font_blob = None
        self.font_preview.delete("all")
        if not self.font_src:
            return
        weight = light = None
        if self.font_range:
            weight = int(self.font_weight.get())
            light = max(self.font_range[0], min(weight, 500))      # small text stays readable
        try:
            blob = fontpack.build(self.font_src, self._font_scale(), weight=weight, light=light,
                                  size=self.font_size.get(), max_bytes=self.info.get("fontmax") or None)
            shown = fontpack.preview(blob)
        except Exception as e:
            self.font_info.configure(text="")
            messagebox.showerror(core.APP_NAME, str(e) if isinstance(e, ValueError)
                                 else "Couldn't use that font (%s)." % e)
            return
        from PIL import Image, ImageTk
        self.font_blob = blob
        self._previews["font"] = ImageTk.PhotoImage(shown.resize((240, 240), Image.LANCZOS))
        self.font_preview.create_image(0, 0, anchor="nw", image=self._previews["font"])
        self.font_info.configure(text="%s, %d KB" % (fontpack.Pack(blob).name, (len(blob) + 1023) // 1024))

    def send_font(self):
        slot = self.font_slot.current()
        if slot < 0:
            return
        if self.font_job:                  # a slider just moved: use what it says now
            self.after_cancel(self.font_job)
            self._redo_font()
        if not self.font_blob:
            messagebox.showinfo(core.APP_NAME, "Choose a font file first.")
            return
        data = self.font_blob
        self.font_bar["value"] = 0

        def fn():
            self.link.put("F", slot, data, progress=lambda p: self.app.q.put(
                ("call", lambda: self.font_bar.configure(value=p))))
            return self.link.imginfo(), self.link.get()

        def done(res):
            self.info, self.state = res
            self._show_state()
            self.status.set('Font %d saved. Click "Use this font" to switch to it.' % (slot + 1))
        self.run("Sending font %d..." % (slot + 1), fn, done)

    def use_font(self):
        slot = self.font_slot.current()
        if FONT_CUSTOM + slot not in dict(self._fonts()):
            messagebox.showinfo(core.APP_NAME, "Send a font to that slot first.")
            return

        def fn():
            self.link.set({"font": FONT_CUSTOM + slot})
            return self.link.get()

        def done(state):
            self.state = state
            self._show_state()
            self.status.set("Now using font %d." % (slot + 1))
        self.run("Saving...", fn, done)

    def remove_font(self):
        slot = self.font_slot.current()
        if slot < 0:
            return

        def fn():
            self.link.delete("F", slot)
            return self.link.imginfo(), self.link.get()

        def done(res):
            self.info, self.state = res
            self._show_state()
            self.status.set("Font %d removed." % (slot + 1))
        self.run("Removing...", fn, done)

    # ---------------------------------------------------------------- startup animation
    def _show_anim_state(self):
        room = self.info.get("anim", 0)
        if not self.link:
            text = "Connect to see the startup animation."
        elif room <= 0:
            text = "This device has no room for a custom startup animation (Waveshare knob only)."
        elif self.info.get("animok"):
            text = "A custom animation is on the device. Up to %.1f MB." % (room / 1e6)
        else:
            text = "Using the built-in startup. You can send a GIF or picture (up to %.1f MB)." % (room / 1e6)
        self.anim_state.configure(text=text)

    def choose_anim(self):
        path = filedialog.askopenfilename(title="Choose a GIF or picture", filetypes=[
            ("GIFs and pictures", "*.gif *.webp *.png *.jpg *.jpeg *.bmp"), ("All files", "*.*")])
        if path:
            self.anim_src = path
            self._redo_anim()

    def _schedule_anim_redo(self):
        if self.anim_redo_job:
            self.after_cancel(self.anim_redo_job)
        self.anim_redo_job = self.after(300, self._redo_anim)

    def _redo_anim(self):
        self.anim_redo_job = None
        if not self.anim_src:
            return
        try:
            self.anim_blob, frames, info = core.make_animation(self.anim_src, self.info.get("anim", 0),
                                                               self.anim_zoom.get())
        except Exception as e:
            messagebox.showerror(core.APP_NAME, "Couldn't use that file (%s)." % e)
            self.anim_src = self.anim_blob = None
            return
        from PIL import Image, ImageTk
        self.anim_tk = [ImageTk.PhotoImage(f.resize((240, 240), Image.LANCZOS)) for f in frames]
        self.anim_ms = max(30, info["frame_ms"]) if info["frames"] > 1 else 0
        self.anim_info.configure(text="%d frame%s, %.1f s, %d KB (quality %d)" % (
            info["frames"], "" if info["frames"] == 1 else "s", info["seconds"], info["bytes"] // 1024,
            info["quality"]))
        if self.anim_job:
            self.after_cancel(self.anim_job)
            self.anim_job = None
        self._anim_tick(0)

    def _anim_tick(self, i):
        if not self.anim_tk:
            return
        self.anim_preview.delete("all")
        self.anim_preview.create_image(0, 0, anchor="nw", image=self.anim_tk[i % len(self.anim_tk)])
        if self.anim_ms and len(self.anim_tk) > 1:
            wait = self.anim_ms if (i + 1) % len(self.anim_tk) else 1200   # pause before it loops
            self.anim_job = self.after(wait, lambda: self._anim_tick(i + 1))

    def send_anim(self):
        if not self.anim_blob:
            messagebox.showinfo(core.APP_NAME, "Choose a GIF or picture first.")
            return
        data = self.anim_blob
        self.anim_bar["value"] = 0

        def fn():
            self.link.put("A", 0, data,
                          progress=lambda p: self.app.q.put(("call", lambda: self.anim_bar.configure(value=p))))
            return self.link.imginfo()

        def done(info):
            self.info = info
            self._show_state()
            self.status.set("Startup animation saved. It plays the next time the device turns on.")
        self.run("Sending animation (%d KB)..." % (len(data) // 1024), fn, done)

    def remove_anim(self):
        def fn():
            self.link.delete("A", 0)
            return self.link.imginfo()

        def done(info):
            self.info = info
            self._show_state()
            self.status.set("Back to the built-in startup.")
        self.run("Removing...", fn, done)

    # ---------------------------------------------------------------- icons
    def _slot_name(self, slot):
        return dict(self.icon_slots).get(slot, "Icon %d" % slot)

    def _icon_slot(self):
        sel = self.icon_tree.selection()
        return int(sel[0]) if sel else -1

    def _clear_icon(self):
        self.icon_data = None
        self.icon_preview.delete("all")

    def choose_icon(self):
        if self._icon_slot() < 0:
            messagebox.showinfo(core.APP_NAME, "Pick which icon to replace in the list first.")
            return
        path = filedialog.askopenfilename(title="Choose an icon picture", filetypes=[
            ("Pictures", "*.png *.jpg *.jpeg *.webp *.bmp *.gif"), ("All files", "*.*")])
        if not path:
            return
        try:
            self.icon_data, img = core.make_icon(path)
        except Exception as e:
            messagebox.showerror(core.APP_NAME, "Couldn't open that picture (%s)." % e)
            return
        from PIL import Image, ImageTk
        big = Image.new("RGBA", (20, 20), (0, 0, 0, 255))
        big.alpha_composite(img)
        self._previews["icon"] = ImageTk.PhotoImage(big.resize((80, 80), Image.NEAREST))
        self.icon_preview.delete("all")
        self.icon_preview.create_image(0, 0, anchor="nw", image=self._previews["icon"])

    def send_icon(self):
        slot = self._icon_slot()
        if slot < 0 or not self.icon_data:
            messagebox.showinfo(core.APP_NAME, "Pick an icon in the list, then choose a picture for it.")
            return
        data = self.icon_data

        def fn():
            self.link.put("I", slot, data)
            return self.link.imginfo()

        def done(info):
            self.info = info
            self._show_state()
            self.status.set("%s icon saved." % self._slot_name(slot))
        self.run("Sending icon...", fn, done)

    def remove_icon(self):
        slot = self._icon_slot()
        if slot < 0:
            return

        def fn():
            self.link.delete("I", slot)
            return self.link.imginfo()

        def done(info):
            self.info = info
            self._show_state()
            self.status.set("%s is back to the built-in icon." % self._slot_name(slot))
        self.run("Removing...", fn, done)


if __name__ == "__main__":
    App().mainloop()
