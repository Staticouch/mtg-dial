"""MTG Dial Flasher - a small window for installing MTG Dial firmware over USB."""
import os
import queue
import threading
import tkinter as tk
import webbrowser
from tkinter import filedialog, messagebox, ttk

import flasher_core as core

PAD = 8


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("%s %s" % (core.APP_NAME, core.APP_VERSION))
        self.minsize(560, 520)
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
        root = ttk.Frame(self, padding=PAD * 2)
        root.pack(fill="both", expand=True)
        root.columnconfigure(1, weight=1)

        ttk.Label(root, text="MTG Dial Flasher", font=("Segoe UI", 16, "bold")).grid(
            row=0, column=0, columnspan=3, sticky="w", pady=(0, PAD))

        ttk.Label(root, text="Device").grid(row=1, column=0, sticky="w", pady=PAD / 2)
        self.board_box = ttk.Combobox(root, state="readonly",
                                      values=[b["label"] for b in core.BOARDS.values()])
        self.board_box.current(0)
        self.board_box.bind("<<ComboboxSelected>>", self._on_board)
        self.board_box.grid(row=1, column=1, sticky="ew", padx=PAD)

        ttk.Label(root, text="USB port").grid(row=2, column=0, sticky="w", pady=PAD / 2)
        self.port_box = ttk.Combobox(root, state="readonly", textvariable=self.port_var)
        self.port_box.grid(row=2, column=1, sticky="ew", padx=PAD)
        ttk.Button(root, text="Refresh", command=self.refresh_ports).grid(row=2, column=2, sticky="ew")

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
                        text="Erase everything first (resets settings, names and game history)").grid(
            row=5, column=0, columnspan=3, sticky="w")

        self.flash_btn = ttk.Button(root, text="Flash", command=self.start_flash)
        self.flash_btn.grid(row=6, column=0, columnspan=3, sticky="ew", pady=PAD, ipady=6)

        self.bar = ttk.Progressbar(root, maximum=100)
        self.bar.grid(row=7, column=0, columnspan=3, sticky="ew")
        ttk.Label(root, textvariable=self.status_var, wraplength=520).grid(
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


if __name__ == "__main__":
    App().mainloop()
