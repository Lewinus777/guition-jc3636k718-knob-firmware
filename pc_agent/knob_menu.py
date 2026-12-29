"""hong-custom: show the radial menu on the knob's own screen (knob firmware 1.4.2-h3+).

Only pieces are sent, never a picture of the whole screen:
- when the set changes: a header, one report per slot (label + key hint) and the slot icons as small
  32x32 greyscale pieces (rendered here from the Windows icon font, 5 reports each);
- while the menu is used: one small state report (closed / menu / adjust, selected slot).
The knob keeps the set and draws the menu itself, so turning stays instant even over Bluetooth.

Out report b0 = 7 (menu channel), b1 = kind, b2 = set id:
  1 header: b3 slot count, b4.. set name (UTF-8, 40 bytes)
  2 slot:   b3 index, b4 flags (1 = adjust slot, 2 = has icon), b5.. label (UTF-8, 56 bytes)
  5 hint:   b3 index, b4.. key hint (UTF-8, 58 bytes; arrows as LVGL symbols)
  3 icon:   b3 index, b4 piece 0..4, b5.. 52 bytes of a 32x32 2-bit-per-pixel alpha map (row-major, MSB first)
  4 state:  b3 0 closed / 1 menu / 2 adjust, b4 selected index, b5 bit0 pinned, bit1 turned cw, bit2 turned ccw,
            b6 run counter (+1 per slot run), b7 0 = keys sent / 1 = failed (knob: green / red ring)
The knob asks for the set with event kind 9 (it also tells this agent that the knob understands b0 = 7).
"""
import zlib

import hid_log

OUT_MENU = 7
K_HEADER, K_SLOT, K_ICON, K_STATE, K_HINT = 1, 2, 3, 4, 5
EV_MENU_REQ = 9
MAX_SLOTS = 12
ICON_PX = 32
ICON_BYTES = ICON_PX * ICON_PX // 4          # 2 bits per pixel = 256
ICON_PIECE = 52
ICON_PIECES = (ICON_BYTES + ICON_PIECE - 1) // ICON_PIECE   # 5

# the knob's small font (Montserrat + LVGL symbols) has no arrows: use LVGL's symbol code points
_ARROWS = {"←": "\uf053", "→": "\uf054", "↑": "\uf077", "↓": "\uf078"}


def _utf8(text, size):
    """UTF-8, cut on a character border, zero padded to size."""
    b = (text or "").encode("utf-8")
    if len(b) > size - 1:
        b = b[:size - 1]
        while b and (b[-1] & 0xC0) == 0x80:   # inside a multi-byte character
            b = b[:-1]
        if b and b[-1] >= 0xC0:               # lead byte without its rest
            b = b[:-1]
    return list(b) + [0] * (size - len(b))


def _hint(slot):
    import draw
    h = draw.slot_hint(slot)
    for a, s in _ARROWS.items():
        h = h.replace(a, s)
    return h


_icon_cache = {}


def _icon_bits(code):
    """32x32 alpha, 2 bits per pixel, or None (no icon font / no code)."""
    if code in _icon_cache:
        return _icon_cache[code]
    bits = None
    try:
        import draw
        from PIL import Image, ImageDraw
        if draw.ICON_FONT and code:
            im = Image.new("L", (ICON_PX * 4, ICON_PX * 4), 0)
            d = ImageDraw.Draw(im)
            f = draw._font(draw.ICON_FONT, int(ICON_PX * 4 * 0.78))
            d.text((ICON_PX * 2, ICON_PX * 2), draw._glyph(code), font=f, anchor="mm", fill=255)
            im = im.resize((ICON_PX, ICON_PX), Image.LANCZOS)
            px = im.tobytes()
            out = bytearray(ICON_BYTES)
            for i, v in enumerate(px):
                q = (v + 42) // 85            # 0..3
                out[i >> 2] |= q << (6 - 2 * (i & 3))
            bits = bytes(out)
    except Exception as e:  # missing Pillow font etc.: labels only
        print(f"[knob-menu] icon {code}: {e}", flush=True)
    _icon_cache[code] = bits
    return bits


def _report(body):
    r = [0] * 63
    r[:len(body)] = body
    return [hid_log.REPORT_ID] + r


def set_id_of(set_name, slots):
    key = repr((set_name, [(s.get("label"), s.get("icon"), _hint(s), "cw" in s) for s in slots[:MAX_SLOTS]]))
    return (zlib.crc32(key.encode("utf-8")) % 255) + 1      # 1..255 (0 = none)


def set_reports(set_name, slots):
    slots = slots[:MAX_SLOTS]
    sid = set_id_of(set_name, slots)
    out = [_report([OUT_MENU, K_HEADER, sid, len(slots)] + _utf8(set_name, 40))]
    icons = []
    for i, s in enumerate(slots):
        bits = _icon_bits(s.get("icon"))
        flags = (1 if "cw" in s else 0) | (2 if bits else 0)
        out.append(_report([OUT_MENU, K_SLOT, sid, i, flags] + _utf8(s.get("label", ""), 56)))
        out.append(_report([OUT_MENU, K_HINT, sid, i] + _utf8(_hint(s), 58)))
        if bits:
            icons.append((i, bits))
    for i, bits in icons:
        for p in range(ICON_PIECES):
            chunk = list(bits[p * ICON_PIECE:(p + 1) * ICON_PIECE])
            out.append(_report([OUT_MENU, K_ICON, sid, i, p] + chunk))
    return sid, out


def state_report(sid, state, sel, pinned=False, flash=0, run_n=0, run_fail=False):
    bits = (1 if pinned else 0) | (2 if flash > 0 else 0) | (4 if flash < 0 else 0)
    return _report([OUT_MENU, K_STATE, sid, state, sel & 0xFF, bits, run_n & 0xFF, 1 if run_fail else 0])


class Mirror:
    """Used by the HID thread. snapshot() reads the menu (window thread object) without locking:
    plain attribute reads, a torn read only means one extra state report."""

    def __init__(self):
        self.enabled = False        # becomes True when the knob asks (EV_MENU_REQ) = firmware understands b0 7
        self.want_set = True
        self.sent_sid = 0
        self.last_state = None
        self._set_cache = (None, None)   # (key, (sid, reports))

    def reset(self):                # knob (re)connected
        self.enabled = False
        self.want_set = True
        self.sent_sid = 0
        self.last_state = None

    def request(self):              # EV_MENU_REQ from the knob
        self.enabled = True
        self.want_set = True

    def _set(self, m):
        key = (m.set_name, id(m.slots))
        if self._set_cache[0] != key:
            self._set_cache = (key, set_reports(m.set_name, m.slots))
        return self._set_cache[1]

    def pending(self, m, heartbeat=False):
        """Reports to send now (list)."""
        if not self.enabled or m is None:
            return []
        sid, reps = self._set(m)
        out = []
        if self.want_set or sid != self.sent_sid:
            out += reps
            self.sent_sid = sid
            self.want_set = False
        run = (getattr(m, "run_n", 0), getattr(m, "run_fail", False))
        if not m.open:
            st = (sid, 0, 0, False, 0) + run
        elif m.adjust is not None:
            st = (sid, 2, m.sel, m.pinned, m.adj_flash) + run
        else:
            st = (sid, 1, m.sel, m.pinned, 0) + run
        if out or heartbeat or st != self.last_state:
            out.append(state_report(*st))
            self.last_state = st
        return out
