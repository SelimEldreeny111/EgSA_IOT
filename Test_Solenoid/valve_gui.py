"""
Uflow valve control panel.

Small desktop GUI for the UflowValve STM32 sketch. Talks to the board's
Serial1 (PA9/PA10) through a USB-serial adapter at 115200 baud and sends
"on", "off" and "status".

Requires: pip install pyserial
Run:      python valve_gui.py
"""

import os
import queue
import re
import sys
import threading
import time
import tkinter as tk
from tkinter import ttk

import serial
import serial.tools.list_ports

BAUD = 115200
RESPONSE_TIMEOUT_MS = 2000
STATE_RE = re.compile(r"\bValve (?:is )?(ON|OFF)\b")
USB_HINTS = ("usb", "ch340", "cp210", "ftdi", "prolific", "pl2303", "st-link", "stlink")

BG = "#F3F4F6"
CARD = "#FFFFFF"
BORDER = "#E5E7EB"
TEXT = "#111827"
MUTED = "#6B7280"
LOG_BG = "#F9FAFB"
GREEN, GREEN_DARK = "#16A34A", "#15803D"
RED, RED_DARK = "#DC2626", "#B91C1C"
BLUE, BLUE_DARK = "#2563EB", "#1D4ED8"
SLATE, SLATE_DARK = "#4B5563", "#374151"
LIGHT, LIGHT_DARK = "#F3F4F6", "#E5E7EB"
AMBER = "#D97706"
GREY = "#9CA3AF"
DISABLED_BG, DISABLED_FG = "#E5E7EB", "#9CA3AF"

STATES = {
    "ON": (GREEN, "VALVE ON", "Open · water flowing"),
    "OFF": (RED, "VALVE OFF", "Closed · water stopped"),
    "PENDING": (AMBER, "SWITCHING…", "Waiting for the controller"),
    "UNKNOWN": (GREY, "UNKNOWN", "Connect to read the valve state"),
}

FONT = "Segoe UI"
MONO = "Consolas"
SCALE = 1.0  # set from screen DPI in main()


def px(n):
    return int(round(n * SCALE))


def tint(color, amount):
    """Blend a hex color toward white by `amount` (0..1)."""
    r, g, b = (int(color[i:i + 2], 16) for i in (1, 3, 5))
    r, g, b = (int(c + (255 - c) * amount) for c in (r, g, b))
    return f"#{r:02x}{g:02x}{b:02x}"


class FlatButton(tk.Label):
    """Flat colored button with hover state (tk.Button ignores colors on some platforms)."""

    def __init__(self, parent, text, color, hover, command, fg="white", **kw):
        kw.setdefault("padx", px(14))
        kw.setdefault("pady", px(8))
        kw.setdefault("font", (FONT, 10, "bold"))
        super().__init__(parent, text=text, fg=fg, cursor="hand2", **kw)
        self.command = command
        self.fg = fg
        self.enabled = True
        self.set_colors(color, hover)
        self.bind("<Enter>", lambda _e: self.enabled and self.config(bg=self.hover))
        self.bind("<Leave>", lambda _e: self.enabled and self.config(bg=self.color))
        self.bind("<ButtonRelease-1>", self._on_click)

    def set_colors(self, color, hover):
        self.color, self.hover = color, hover
        if self.enabled:
            self.config(bg=color)

    def set_enabled(self, enabled):
        self.enabled = enabled
        self.config(bg=self.color if enabled else DISABLED_BG,
                    fg=self.fg if enabled else DISABLED_FG,
                    cursor="hand2" if enabled else "arrow")

    def _on_click(self, event):
        inside = 0 <= event.x < self.winfo_width() and 0 <= event.y < self.winfo_height()
        if self.enabled and inside:
            self.command()


class ValveApp:
    def __init__(self, root):
        self.root = root
        self.ser = None
        self.stop_event = None
        self.rx = queue.Queue()
        self.port_map = {}
        self.state = "UNKNOWN"     # last state confirmed by the controller
        self.state_time = None
        self.pending_job = None

        self._build_ui()
        self.refresh_ports()
        self._set_connected(False)
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.after(50, self._poll)

    # ---------- UI ----------

    def _build_ui(self):
        root = self.root
        root.title("Uflow Valve Control")
        root.configure(bg=BG)
        root.resizable(False, False)
        # PyInstaller unpacks bundled files to sys._MEIPASS
        base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
        icon = os.path.join(base, "valve.ico")
        if os.path.exists(icon):
            root.iconbitmap(default=icon)

        root.option_add("*TCombobox*Listbox.font", (FONT, 9))
        root.option_add("*TCombobox*Listbox.selectBackground", BLUE)
        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure("TCombobox", padding=px(4), arrowsize=px(12), arrowcolor=MUTED,
                        fieldbackground=CARD, background=CARD, bordercolor=BORDER,
                        lightcolor=CARD, darkcolor=CARD)
        style.map("TCombobox", fieldbackground=[("readonly", CARD), ("disabled", BG)],
                  bordercolor=[("focus", BLUE)])

        outer = tk.Frame(root, bg=BG, padx=px(16), pady=px(14))
        outer.pack(fill="both", expand=True)

        tk.Label(outer, text="Uflow Valve Control", bg=BG, fg=TEXT,
                 font=(FONT, 14, "bold")).pack(anchor="w")
        tk.Label(outer, text="WFD0606L2C3 · 12 V latching · STM32F401 + TB6612FNG",
                 bg=BG, fg=MUTED, font=(FONT, 9)).pack(anchor="w", pady=(0, px(10)))

        # Connection
        conn = self._card(outer)
        conn.columnconfigure(0, weight=1)
        self._section_label(conn, "CONNECTION").grid(row=0, column=0, columnspan=3,
                                                     sticky="w", pady=(0, px(6)))
        self.port_var = tk.StringVar()
        self.port_box = ttk.Combobox(conn, textvariable=self.port_var, state="readonly",
                                     width=30, font=(FONT, 9))
        self.port_box.grid(row=1, column=0, sticky="ew")
        self.refresh_btn = FlatButton(conn, "↻", LIGHT, LIGHT_DARK, self.refresh_ports,
                                      fg=TEXT, padx=px(8), pady=0, font=(FONT, 11))
        self.refresh_btn.grid(row=1, column=1, sticky="ns", padx=(px(6), 0))
        self.connect_btn = FlatButton(conn, "Connect", BLUE, BLUE_DARK, self.toggle_connection,
                                      width=10, pady=0, font=(FONT, 9, "bold"))
        self.connect_btn.grid(row=1, column=2, sticky="ns", padx=(px(6), 0))

        # State + controls
        card = self._card(outer)
        head = tk.Frame(card, bg=CARD)
        head.pack(fill="x")
        self._section_label(head, "VALVE STATE").pack(side="left")
        self.read_link = tk.Label(head, text="Read state", bg=CARD, fg=BLUE,
                                  font=(FONT, 8, "underline"), cursor="hand2")
        self.read_link.pack(side="right")
        self.read_link.bind("<Button-1>", lambda _e: self.send("status"))

        body = tk.Frame(card, bg=CARD)
        body.pack(fill="x", pady=(px(8), 0))
        size, inset = px(68), px(12)
        self.lamp = tk.Canvas(body, width=size, height=size, bg=CARD, highlightthickness=0)
        self.lamp.pack(side="left")
        self.lamp_halo = self.lamp.create_oval(1, 1, size - 1, size - 1, outline="")
        self.lamp_core = self.lamp.create_oval(inset, inset, size - inset, size - inset, outline="")

        text = tk.Frame(body, bg=CARD)
        text.pack(side="left", padx=(px(14), 0))
        self.state_title = tk.Label(text, bg=CARD, font=(FONT, 16, "bold"))
        self.state_title.pack(anchor="w")
        self.state_sub = tk.Label(text, bg=CARD, fg=MUTED, font=(FONT, 9))
        self.state_sub.pack(anchor="w")
        self.state_time_lbl = tk.Label(text, bg=CARD, fg=MUTED, font=(FONT, 8))
        self.state_time_lbl.pack(anchor="w", pady=(px(3), 0))

        controls = tk.Frame(card, bg=CARD)
        controls.pack(fill="x", pady=(px(14), 0))
        controls.columnconfigure((0, 1), weight=1, uniform="btn")
        self.on_btn = FlatButton(controls, "ON", GREEN, GREEN_DARK, lambda: self.send("on"),
                                 font=(FONT, 11, "bold"), pady=px(9))
        self.on_btn.grid(row=0, column=0, sticky="ew", padx=(0, px(5)))
        self.off_btn = FlatButton(controls, "OFF", RED, RED_DARK, lambda: self.send("off"),
                                  font=(FONT, 11, "bold"), pady=px(9))
        self.off_btn.grid(row=0, column=1, sticky="ew", padx=(px(5), 0))

        # Activity log
        logcard = self._card(outer, last=True)
        self._section_label(logcard, "ACTIVITY").pack(anchor="w", pady=(0, px(6)))
        self.log = tk.Text(logcard, height=7, width=44, bg=LOG_BG, fg=TEXT, font=(MONO, 9),
                           relief="flat", highlightthickness=1, highlightbackground=BORDER,
                           highlightcolor=BORDER, padx=px(8), pady=px(6), wrap="word",
                           state="disabled", cursor="arrow")
        self.log.pack(fill="both")
        self.log.tag_config("time", foreground=GREY)
        self.log.tag_config("tx", foreground=BLUE)
        self.log.tag_config("rx", foreground=TEXT)
        self.log.tag_config("info", foreground=MUTED)
        self.log.tag_config("warn", foreground=AMBER)

        # Status bar
        bar = tk.Frame(root, bg=CARD, highlightthickness=1, highlightbackground=BORDER,
                       highlightcolor=BORDER)
        bar.pack(fill="x", side="bottom")
        self.status_dot = tk.Label(bar, text="●", bg=CARD, fg=GREY, font=(FONT, 9))
        self.status_dot.pack(side="left", padx=(px(12), px(4)), pady=px(4))
        self.status_lbl = tk.Label(bar, bg=CARD, fg=MUTED, font=(FONT, 9))
        self.status_lbl.pack(side="left")

    def _card(self, parent, last=False):
        card = tk.Frame(parent, bg=CARD, highlightthickness=1, highlightbackground=BORDER,
                        highlightcolor=BORDER, padx=px(14), pady=px(12))
        card.pack(fill="x", pady=(0, 0 if last else px(10)))
        return card

    def _section_label(self, parent, text):
        return tk.Label(parent, text=text, bg=CARD, fg=MUTED, font=(FONT, 8, "bold"))

    def _render_state(self, state):
        color, title, sub = STATES[state]
        if self.ser is None and state in ("ON", "OFF"):
            sub = "Last known state · not connected"
        self.lamp.itemconfig(self.lamp_halo, fill=tint(color, 0.75))
        self.lamp.itemconfig(self.lamp_core, fill=color)
        self.state_title.config(text=title, fg=MUTED if state == "UNKNOWN" else color)
        self.state_sub.config(text=sub)
        if self.state_time:
            self.state_time_lbl.config(text=f"Last confirmed: {self.state} at {self.state_time}")
        else:
            self.state_time_lbl.config(text="Last confirmed: —")

    def _set_controls(self, enabled):
        self.on_btn.set_enabled(enabled)
        self.off_btn.set_enabled(enabled)

    def _set_connected(self, connected, device=None):
        if connected:
            self.connect_btn.config(text="Disconnect")
            self.connect_btn.set_colors(SLATE, SLATE_DARK)
            self.port_box.config(state="disabled")
            self.status_dot.config(fg=GREEN)
            self.status_lbl.config(text=f"Connected · {device} · {BAUD} baud")
        else:
            self.connect_btn.config(text="Connect")
            self.connect_btn.set_colors(BLUE, BLUE_DARK)
            self.port_box.config(state="readonly")
            self.status_dot.config(fg=GREY)
            self.status_lbl.config(text="Not connected")
        self.refresh_btn.set_enabled(not connected)
        self.read_link.config(fg=BLUE if connected else DISABLED_FG,
                              cursor="hand2" if connected else "arrow")
        self._set_controls(connected)
        self._render_state(self.state)

    def _log(self, text, tag="rx"):
        prefix = {"tx": "→ ", "rx": "← ", "info": "• ", "warn": "! "}[tag]
        self.log.config(state="normal")
        self.log.insert("end", time.strftime("%H:%M:%S") + "  ", "time")
        self.log.insert("end", prefix + text + "\n", tag)
        if int(self.log.index("end-1c").split(".")[0]) > 300:
            self.log.delete("1.0", "100.0")
        self.log.see("end")
        self.log.config(state="disabled")

    # ---------- Serial ----------

    def refresh_ports(self):
        ports = sorted(serial.tools.list_ports.comports(), key=lambda p: (len(p.device), p.device))
        self.port_map = {}
        for p in ports:
            desc = p.description.replace(f"({p.device})", "").strip()
            self.port_map[f"{p.device} · {desc}"] = p.device
        labels = list(self.port_map)
        self.port_box["values"] = labels
        if self.port_var.get() not in self.port_map:
            usb = [l for l in labels
                   if any(h in l.lower() for h in USB_HINTS) and "bluetooth" not in l.lower()]
            self.port_var.set(usb[0] if usb else (labels[0] if labels else ""))

    def toggle_connection(self):
        if self.ser:
            self.disconnect()
        else:
            self.connect()

    def connect(self):
        device = self.port_map.get(self.port_var.get())
        if not device:
            self._log("Select a COM port first", "warn")
            return
        try:
            ser = serial.Serial()
            ser.port = device
            ser.baudrate = BAUD
            ser.timeout = 0.1
            ser.dtr = False   # don't reset boards with auto-reset wiring
            ser.rts = False
            ser.open()
        except (serial.SerialException, OSError) as e:
            self._log(f"Cannot open {device}: {e}", "warn")
            return
        self.ser = ser
        self.stop_event = threading.Event()
        threading.Thread(target=self._read_loop, args=(ser, self.stop_event), daemon=True).start()
        self._set_connected(True, device)
        self._log(f"Connected to {device} @ {BAUD}", "info")
        self.root.after(300, lambda: self.send("status"))

    def disconnect(self, log=True):
        self._cancel_pending()
        if self.ser:
            self.stop_event.set()
            try:
                self.ser.close()
            except (serial.SerialException, OSError):
                pass
            self.ser = None
            if log:
                self._log("Disconnected", "info")
        self._set_connected(False)

    def _read_loop(self, ser, stop):
        buf = b""
        while not stop.is_set():
            try:
                data = ser.read(ser.in_waiting or 1)
            except (serial.SerialException, OSError, TypeError) as e:
                if not stop.is_set():
                    self.rx.put(("error", str(e)))
                return
            if not data:
                continue
            buf += data
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode(errors="replace").strip()
                if text:
                    self.rx.put(("line", text))

    def send(self, cmd):
        if not self.ser:
            return
        try:
            self.ser.write((cmd + "\n").encode("ascii"))
        except (serial.SerialException, OSError) as e:
            self._log(f"Write failed: {e}", "warn")
            self.disconnect()
            return
        self._log(cmd, "tx")
        self._cancel_pending()
        if cmd in ("on", "off"):
            self._set_controls(False)
            self._render_state("PENDING")
        self.pending_job = self.root.after(RESPONSE_TIMEOUT_MS, self._on_timeout)

    def _poll(self):
        try:
            while True:
                kind, payload = self.rx.get_nowait()
                if kind == "line":
                    self._handle_line(payload)
                elif kind == "error" and self.ser:
                    self._log(f"Connection lost: {payload}", "warn")
                    self.disconnect(log=False)
        except queue.Empty:
            pass
        self.root.after(50, self._poll)

    def _handle_line(self, line):
        self._log(line, "rx")
        match = STATE_RE.search(line)
        if match:
            self._cancel_pending()
            self.state = match.group(1)
            self.state_time = time.strftime("%H:%M:%S")
            self._set_controls(self.ser is not None)
            self._render_state(self.state)

    def _on_timeout(self):
        self.pending_job = None
        self._log("No response from controller", "warn")
        self._set_controls(self.ser is not None)
        self._render_state(self.state)

    def _cancel_pending(self):
        if self.pending_job:
            self.root.after_cancel(self.pending_job)
            self.pending_job = None

    def close(self):
        self.disconnect(log=False)
        self.root.destroy()


def enable_dpi_awareness():
    try:
        import ctypes
        ctypes.windll.shcore.SetProcessDpiAwareness(1)
    except (AttributeError, OSError):
        pass


def main():
    global SCALE
    enable_dpi_awareness()
    root = tk.Tk()
    SCALE = root.winfo_fpixels("1i") / 96
    ValveApp(root)
    root.mainloop()


if __name__ == "__main__":
    main()
