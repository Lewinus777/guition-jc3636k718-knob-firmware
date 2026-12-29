"""hong-custom: knob scrolling goes to a pinned spot (e.g. a document on the second monitor) while the mouse
stays where it is.

Pin / unpin: point at the window to scroll and press the pin hotkey (default Ctrl+Alt+S, config key
"scroll_pin_hotkey"). While pinned, the knob (Scroll mode, firmware 1.4.2-h9+) sends small "turned n detents"
events instead of wheel input, so it works over Bluetooth too, and this module turns them into wheel notches at
the pinned spot: one SendInput batch = move there, wheel, move back. Windows handles injected input in order, so
the wheel lands on the window under the pinned spot. The cursor is then put back exactly (SetCursorPos).
"""
import ctypes as C
import time
from ctypes import wintypes as W

import actions

user32 = C.WinDLL("user32", use_last_error=True)
user32.GetCursorPos.argtypes = [C.POINTER(W.POINT)]
user32.SetCursorPos.argtypes = [C.c_int, C.c_int]
user32.WindowFromPoint.argtypes = [W.POINT]
user32.WindowFromPoint.restype = W.HWND
user32.GetAncestor.argtypes = [W.HWND, W.UINT]
user32.GetAncestor.restype = W.HWND
user32.IsWindow.argtypes = [W.HWND]
user32.GetSystemMetrics.argtypes = [C.c_int]
GA_ROOT = 2
SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN, SM_CXVIRTUALSCREEN, SM_CYVIRTUALSCREEN = 76, 77, 78, 79
MOUSEEVENTF_MOVE, MOUSEEVENTF_ABSOLUTE, MOUSEEVENTF_VIRTUALDESK = 0x0001, 0x8000, 0x4000


def _cursor():
    p = W.POINT()
    user32.GetCursorPos(C.byref(p))
    return p.x, p.y


def _abs(x, y):
    vx, vy = user32.GetSystemMetrics(SM_XVIRTUALSCREEN), user32.GetSystemMetrics(SM_YVIRTUALSCREEN)
    vw, vh = max(1, user32.GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1), max(1, user32.GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1)
    return int(round((x - vx) * 65535 / vw)), int(round((y - vy) * 65535 / vh))


def _move(x, y):
    ax, ay = _abs(x, y)
    i = actions.INPUT(type=actions.INPUT_MOUSE)
    i.u.mi = actions.MOUSEINPUT(dx=ax, dy=ay, mouseData=0,
                                dwFlags=MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                                time=0, dwExtraInfo=actions.AGENT_TAG)
    return i


def _wheel(delta, horizontal):
    i = actions.INPUT(type=actions.INPUT_MOUSE)
    i.u.mi = actions.MOUSEINPUT(dx=0, dy=0, mouseData=int(delta) & 0xFFFFFFFF,
                                dwFlags=actions.MOUSEEVENTF_HWHEEL if horizontal else actions.MOUSEEVENTF_WHEEL,
                                time=0, dwExtraInfo=actions.AGENT_TAG)
    return i


class RemoteScroll:
    def __init__(self, notches=1.0):
        self.target = None      # (x, y, root hwnd) or None
        self.notches = notches  # wheel notches per knob detent (config "scroll_pin_notches")

    @property
    def pinned(self):
        if self.target and not user32.IsWindow(self.target[2]):
            print("[pin] pinned window closed - unpinned", flush=True)
            self.target = None
        return self.target is not None

    def toggle(self):
        """Pin the spot under the mouse, or unpin. Returns True when now pinned."""
        if self.target:
            self.target = None
            print("[pin] scroll target cleared", flush=True)
            return False
        x, y = _cursor()
        root = user32.GetAncestor(user32.WindowFromPoint(W.POINT(x, y)), GA_ROOT)
        if not root:
            return False
        self.target = (x, y, root)
        print(f"[pin] scroll target at {x},{y}", flush=True)
        return True

    def scroll(self, detents, horizontal=False):
        """detents > 0 = clockwise = down (vertical) / right (horizontal)."""
        if not self.pinned or not detents:
            return
        tx, ty, _ = self.target
        cx, cy = _cursor()
        delta = round(detents * self.notches * 120)
        if not horizontal:
            delta = -delta                       # wheel + = up
        try:
            actions._send([_move(tx, ty), _wheel(delta, horizontal), _move(cx, cy)])
        except OSError as e:
            print("[pin] send failed:", e, flush=True)
        time.sleep(0.004)
        user32.SetCursorPos(cx, cy)              # exact position (absolute moves can be off by a pixel)
