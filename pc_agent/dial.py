"""The desk knob in Radial mode (vendor HID): reader thread, 'agent alive' beat, events -> Menu calls.

  dial turn (menu closed) = open menu        dial turn (open) = move selection (clockwise = next)
  dial tap  (open)        = run selected     dial tap (closed) = nothing
  side swipe = next / previous set (opens the menu to show it)
  adjust mode: turn = cw / ccw keys; tap / side swipe = done (closes), swipe down = back to the menu
  vertical swipe (fw 1.2.9): down = one step back (adjust -> menu, menu -> closed), up = close all.
  pinned menu: turn = select, tap = run and the menu stays; in adjust mode tap / swipe down /
  side swipe = back to the menu; swipe up = unpin and close (like the hotkey).

The knob only sends turn / tap / swipe events; which keys get sent is decided by the config only.
Needs `pip install hidapi`.
"""
import queue
import threading
import time
from ctypes import wintypes as W

import hid_log
import menu
import browser_scroll  # hong-custom
import knob_menu      # hong-custom: menu on the knob screen
import paths
from overlay import user32

WM_APP_DIAL = 0x8002  # events queued -> handle them on the window thread
WM_APP_KNOB = 0x8003  # knob connected / lost -> the app updates the tray tip
EV_TURN, EV_TAP, EV_SWIPE, EV_SWIPE_V = 1, 2, 3, 4  # SWIPE (fw 29w): delta +1 = finger left = next set
# SWIPE_V (fw 1.2.9): delta +1 = finger up = close all, -1 = finger down = one step back
# output report: Report ID + 63 bytes. The dial does not read the content -- arrival alone means 'agent alive'
ALIVE_REPORT = [hid_log.REPORT_ID, 1] + [0] * 62
# hong-custom: byte 2 = 'B', byte 3 = 1 -> the browser in front is on a listed site (knob fw 1.4.2-h1+; older fw ignores it)
BROWSER_TAG = 0x42


PIN_TAG = 0x54  # hong-custom h9: byte 4 = 'T', byte 5 = 1 -> knob Scroll sends EV_SCROLL_* to this agent
EV_SCROLL_V, EV_SCROLL_H = 10, 11


def alive_report(browser, pinned=False):
    return [hid_log.REPORT_ID, 1, BROWSER_TAG, 1 if browser else 0, PIN_TAG, 1 if pinned else 0] + [0] * 58
ALIVE_EVERY_S = 1.0

user32.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
user32.PostMessageW.restype = W.BOOL


class Dial:
    def __init__(self, m, hwnd):
        """m = the Menu, hwnd = the window whose thread handles WM_APP_DIAL / WM_APP_KNOB."""
        self.menu = m
        self.hwnd = hwnd
        self.connected = False
        self.events = queue.Queue()
        self._t_prev = None
        self.browser_scroll = browser_scroll.Monitor(paths.data(browser_scroll.CONFIG))
        self.mirror = knob_menu.Mirror()
        self.rscroll = None  # set by the app (remote_scroll.RemoteScroll)

    def start(self):
        self.browser_scroll.start()
        threading.Thread(target=self._hid_thread, daemon=True).start()

    # ---- reader thread: only queues + wakes the window thread ----
    def _hid_thread(self):
        said_wait = False
        while True:
            h = hid_log.open_knob()
            if h is None:
                if not said_wait:
                    print("[agent] knob not found - waiting (USB or Bluetooth; Radial mode needs no setup)", flush=True)
                    said_wait = True
                time.sleep(2)
                continue
            said_wait = False
            print("[agent] knob connected", flush=True)
            self._set_connected(True)
            last_seq = None
            last_beat = 0.0
            last_browser = None
            last_pinned = None
            self.mirror.reset()
            try:
                while True:
                    now = time.monotonic()
                    browser = self.browser_scroll.active()
                    beat = now - last_beat >= ALIVE_EVERY_S
                    pinned = bool(self.rscroll and self.rscroll.pinned)
                    if beat or browser != last_browser or pinned != last_pinned:  # 'agent alive' (fw 29v) + flags
                        last_beat = now
                        last_browser = browser
                        last_pinned = pinned
                        h.write(alive_report(browser, pinned))
                    # menu on the knob screen: set pieces when the set changes, a small state report per change.
                    # Paced (6 reports, then 12 ms) so the knob's receive queue never overflows.
                    for i, r in enumerate(self.mirror.pending(self.menu, heartbeat=beat)):
                        if i and i % 6 == 0:
                            time.sleep(0.012)
                        h.write(r)
                    data = h.read(64, 20 if self.mirror.enabled else 250)
                    if not data:
                        continue
                    ev = hid_log.parse(data)
                    if ev is None or ev[3] != hid_log.PROTO_VER:
                        continue
                    kind, delta, seq, _ = ev
                    if kind == hid_log.EV_SETTINGS:  # fw 1.3.0 reply to the settings window - not a hand event
                        last_seq = seq
                        continue
                    if seq == last_seq:
                        continue
                    last_seq = seq
                    if kind == knob_menu.EV_MENU_REQ:  # the knob wants the current set (and can show the menu)
                        self.mirror.request()
                        continue
                    if kind in (EV_SCROLL_V, EV_SCROLL_H):  # pinned scroll: right here, no window thread round trip
                        if self.rscroll:
                            self.rscroll.scroll(delta, kind == EV_SCROLL_H)
                        continue
                    self.events.put((kind, delta, time.perf_counter()))
                    user32.PostMessageW(self.hwnd, WM_APP_DIAL, 0, 0)
            except OSError as e:
                print(f"[agent] knob lost ({e}) - reconnecting", flush=True)
            finally:
                h.close()
                self._set_connected(False)

    def _set_connected(self, on):  # reader thread -> window thread
        self.connected = on
        user32.PostMessageW(self.hwnd, WM_APP_KNOB, 0, 0)

    # ---- window thread ----
    def on_dial_message(self):
        """WM_APP_DIAL: handle every queued event."""
        while True:
            try:
                kind, delta, t_recv = self.events.get_nowait()
            except queue.Empty:
                break
            if menu.TIMING:  # DESK_AGENT_TIMING=1: where does a dial step wait?
                now = time.perf_counter()
                gap = (t_recv - self._t_prev) * 1000 if self._t_prev else 0
                self._t_prev = t_recv
                print(f"[timing] ev {kind} {delta:+d}  hid gap {gap:6.1f} ms  recv->dispatch "
                      f"{(now - t_recv) * 1000:5.1f} ms", flush=True)
            self.menu.ev_t = t_recv
            self.handle(kind, delta)

    def handle(self, kind, delta):
        m = self.menu
        if m.pending is not None:  # keys still being sent
            return
        m.src = "dial"
        if m.pinned and kind == EV_SWIPE_V and delta == 1:  # swipe up = close all, pin included
            m.close_menu("unpin", m.adjust["label"] if m.adjust is not None else "")
            return
        if m.pinned and m.adjust is not None and kind in (EV_TAP, EV_SWIPE, EV_SWIPE_V):
            m.leave_adjust()  # pinned: leaving adjust goes back to the menu, never closes it
            return
        if kind == EV_SWIPE_V and delta in (1, -1):
            if not m.open or m.pinned:
                return  # closed: nothing to go back from; pinned: swipe down does not close (up does, above)
            if m.adjust is not None and delta < 0:
                m.leave_adjust()
            else:
                m.close_menu("close", m.adjust["label"] if m.adjust is not None else "")
            return
        if m.adjust is not None:
            if kind == EV_TURN:
                m.adjust_step(delta)
            elif kind in (EV_TAP, EV_SWIPE):
                m.close_menu("done", m.adjust["label"])
            return
        if kind == EV_TURN:
            if not m.open:
                m.open_menu()  # first turn only opens; selection starts at slot 0
                return
            m.select_step(delta)
        elif kind == EV_SWIPE and delta in (1, -1):
            if len(m.sets) < 2:
                return
            m.switch_set(delta)
            m.log("set", m.set_name)
            if not m.open:
                m.open_menu()  # show which set is now active; idle close as usual
            else:
                m.refresh()
        elif kind == EV_TAP and m.open:
            m.run_selected()
