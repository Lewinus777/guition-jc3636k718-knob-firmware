// hong-custom: the PC agent's radial menu drawn on the knob screen (Radial mode).
// The agent sends the set once (header, slots, hints, 32x32 icon pieces - pc_agent/knob_menu.py) and then
// only a small state report per change (closed / menu / adjust, selected slot). The knob draws the menu with
// LVGL objects, so turning only moves the highlight - no picture goes over USB / Bluetooth.
// The knob asks for the set with event kind AGENT_EV_MENU_REQ; that also tells the agent this firmware
// understands the menu channel (older agents ignore the event, older firmware never sends it).
#pragma once

LV_FONT_DECLARE(font_kr20);

#define KM_MAX        12
#define KM_ICON       32
#define KM_ICON_PCS   5
#define KM_LIVE_MS    3000          // state older than this = agent not mirroring (it repeats the state every second)
#define KM_REQ_MS     1500
enum { KM_HEADER = 1, KM_SLOT = 2, KM_PIECE = 3, KM_STATE = 4, KM_HINT = 5 };

struct KmSlot {
  char label[57];
  char hint[59];
  uint8_t flags;                    // 1 adjust slot, 2 has icon
  uint8_t pcs;                      // icon pieces received (bit mask)
  bool got_slot, got_hint;
  uint8_t a8[KM_ICON * KM_ICON];    // icon, 8-bit alpha
  lv_image_dsc_t dsc;
};
struct KmSet {
  uint8_t sid, n;
  bool hdr;
  char name[41];
  KmSlot s[KM_MAX];
};
static KmSet *km = NULL;            // PSRAM
static uint8_t km_st = 0, km_sel = 0, km_bits = 0, km_st_sid = 0;
static uint32_t km_st_t = 0;
static int16_t km_run_n = -1;       // agent's 'slot ran' counter (b6), -1 = not seen yet
static bool km_dirty = true, km_set_dirty = true;
static uint32_t km_req_t = 0;
static uint8_t km_req_n = 0;        // requests without any answer (an older agent never answers: stop after a few)
static bool km_was_radial = false;

// BLE: the host task puts menu reports here, loop takes them
#define KM_RING 32
static uint8_t (*km_ring)[AGENT_REPORT_SIZE] = NULL;
static volatile uint16_t km_ring_w = 0;
static uint16_t km_ring_r = 0;
static portMUX_TYPE km_mux = portMUX_INITIALIZER_UNLOCKED;

// UI
static lv_obj_t *km_root = NULL, *km_wedge, *km_rim, *km_adj_ring, *km_adj_flash, *km_name, *km_cicon, *km_cchar,
                *km_label, *km_hint, *km_chev[2];
static lv_obj_t *km_icon[KM_MAX], *km_char[KM_MAX];
static bool km_shown = false;

static void km_init() {
  km = (KmSet *)heap_caps_calloc(1, sizeof(KmSet), MALLOC_CAP_SPIRAM);
  km_ring = (uint8_t (*)[AGENT_REPORT_SIZE])heap_caps_calloc(KM_RING, AGENT_REPORT_SIZE, MALLOC_CAP_SPIRAM);
  if (!km || !km_ring) DLog.println("[km] no PSRAM - knob menu off");
}

static void km_ble_push(const uint8_t *r, uint16_t len) {     // host task
  if (!km_ring) return;
  portENTER_CRITICAL(&km_mux);
  uint16_t w = km_ring_w;
  memset(km_ring[w % KM_RING], 0, AGENT_REPORT_SIZE);
  memcpy(km_ring[w % KM_RING], r, len < AGENT_REPORT_SIZE ? len : AGENT_REPORT_SIZE);
  km_ring_w = w + 1;
  portEXIT_CRITICAL(&km_mux);
}

static inline void km_copy_str(char *dst, const uint8_t *src, int n) {
  memcpy(dst, src, n);
  dst[n] = 0;
  dst[n - 1] = 0;                   // agent sends zero-terminated, padded text; never trust it
}

static bool km_complete() {
  if (!km || !km->hdr || !km->n) return false;
  for (int i = 0; i < km->n; i++) {
    const KmSlot &s = km->s[i];
    if (!s.got_slot || !s.got_hint) return false;
    if ((s.flags & 2) && s.pcs != (1 << KM_ICON_PCS) - 1) return false;
  }
  return true;
}

// one menu report (b0 = SET_OUT_MENU)
static void km_rx(const uint8_t *r) {
  if (!km) return;
  uint8_t kind = r[1], sid = r[2];
  if (kind == KM_HEADER) {
    if (sid != km->sid || !km->hdr) {
      memset(km, 0, sizeof(KmSet));
      km->sid = sid;
    }
    km->n = r[3] > KM_MAX ? KM_MAX : r[3];
    km_copy_str(km->name, r + 4, 40);
    km->hdr = true;
    km_set_dirty = km_dirty = true;
    return;
  }
  if (kind == KM_STATE) {
    km_st_sid = sid;
    if (r[3] != km_st || r[4] != km_sel || r[5] != km_bits) km_dirty = true;
    km_st = r[3] > 2 ? 0 : r[3];
    km_sel = r[4];
    km_bits = r[5];
    km_st_t = millis();
    km_req_n = 0;
    if (km_run_n >= 0 && r[6] != (uint8_t)km_run_n) fx_ring(r[7] == 0);   // b7 0 = ok -> green, else red
    km_run_n = r[6];
    return;
  }
  if (sid != km->sid || !km->hdr || r[3] >= km->n) return;     // piece of another set: wait for its header
  KmSlot &s = km->s[r[3]];
  if (kind == KM_SLOT) {
    s.flags = r[4];
    km_copy_str(s.label, r + 5, 56);
    s.got_slot = true;
  } else if (kind == KM_HINT) {
    km_copy_str(s.hint, r + 4, 58);
    s.got_hint = true;
  } else if (kind == KM_PIECE && r[4] < KM_ICON_PCS) {
    // 52 bytes of 2-bit alpha = 208 pixels per piece
    int px0 = r[4] * 52 * 4;
    for (int b = 0; b < 52; b++) {
      uint8_t v = r[5 + b];
      for (int k = 0; k < 4; k++) {
        int p = px0 + b * 4 + k;
        if (p < KM_ICON * KM_ICON) s.a8[p] = ((v >> (6 - 2 * k)) & 3) * 85;
      }
    }
    s.pcs |= 1 << r[4];
  }
  km_set_dirty = km_dirty = true;
}

static void km_drain_ble() {
  while (km_ring && km_ring_r != km_ring_w) {
    uint8_t r[AGENT_REPORT_SIZE];
    portENTER_CRITICAL(&km_mux);
    if ((uint16_t)(km_ring_w - km_ring_r) > KM_RING) km_ring_r = km_ring_w - KM_RING;   // overrun: keep the newest
    memcpy(r, km_ring[km_ring_r % KM_RING], sizeof r);
    km_ring_r++;
    portEXIT_CRITICAL(&km_mux);
    km_rx(r);
  }
}

// the agent mirrors its menu and the state is fresh
static bool km_live() {
  return km && km_st_t && millis() - km_st_t < KM_LIVE_MS && agent_alive();
}
// Radial + mirrored + PC menu closed -> vertical swipe may change the knob mode
static bool km_menu_closed() { return km_live() && km_st == 0; }

static lv_obj_t *km_plain(lv_obj_t *parent) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  return o;
}
static lv_obj_t *km_arc(lv_obj_t *parent, int r_out, int width, uint32_t color) {
  lv_obj_t *a = lv_arc_create(parent);
  lv_obj_remove_style_all(a);
  lv_obj_set_size(a, r_out * 2, r_out * 2);
  lv_obj_center(a);
  lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
  lv_arc_set_bg_angles(a, 0, 360);
  lv_obj_set_style_arc_opa(a, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_arc_width(a, width, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(a, lv_color_hex(color), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(a, false, LV_PART_INDICATOR);
  lv_obj_set_style_arc_opa(a, LV_OPA_COVER, LV_PART_INDICATOR);
  return a;
}
static lv_obj_t *km_text(lv_obj_t *parent, const lv_font_t *f, uint32_t color) {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
  lv_obj_set_width(l, 230);
  return l;
}
static lv_obj_t *km_img(lv_obj_t *parent) {
  lv_obj_t *i = lv_image_create(parent);
  lv_obj_set_style_image_recolor_opa(i, LV_OPA_COVER, 0);
  lv_obj_set_style_image_recolor(i, lv_color_hex(0xB2B2B8), 0);
  return i;
}

#define KM_BG       0x1C1C1E
#define KM_RIM      0x2E2E31
#define KM_ICON_C   0xB2B2B8
#define KM_SEL_FILL 0x1E2C42
#define KM_ACCENT   0x0A84FF
#define KM_SUB      0x9898A0

static void km_build() {
  if (km_root || !km) return;
  const int R = LCD_W / 2 - 4;
  km_root = km_plain(lv_screen_active());
  lv_obj_set_size(km_root, LCD_W, LCD_H);
  lv_obj_center(km_root);
  lv_obj_set_style_bg_color(km_root, lv_color_hex(KM_BG), 0);
  lv_obj_set_style_bg_opa(km_root, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(km_root, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_color(km_root, lv_color_hex(KM_RIM), 0);
  lv_obj_set_style_border_width(km_root, 2, 0);
  km_wedge = km_arc(km_root, R - 2, (int)(R * 0.43f), KM_SEL_FILL);
  km_rim = km_arc(km_root, R - 2, (int)(R * 0.06f), KM_ACCENT);
  km_adj_ring = km_arc(km_root, R - 2, (int)(R * 0.035f), 0x3A3A3E);
  lv_arc_set_angles(km_adj_ring, 0, 360);
  km_adj_flash = km_arc(km_root, R - 2, (int)(R * 0.035f), KM_ACCENT);
  for (int i = 0; i < KM_MAX; i++) {
    km_icon[i] = km_img(km_root);
    km_char[i] = km_text(km_root, &font_kr20, KM_ICON_C);
    lv_obj_set_width(km_char[i], 40);
  }
  km_name = km_text(km_root, &font_kr20, KM_SUB);
  km_cicon = km_img(km_root);
  lv_obj_set_style_image_recolor(km_cicon, lv_color_white(), 0);
  km_cchar = km_text(km_root, &lv_font_montserrat_24, 0xFFFFFF);
  km_label = km_text(km_root, &font_kr20, 0xF5F5F7);
  km_hint = km_text(km_root, &lv_font_montserrat_14, KM_SUB);
  for (int k = 0; k < 2; k++) {
    km_chev[k] = km_text(km_root, &lv_font_montserrat_24, KM_ICON_C);
    lv_obj_set_width(km_chev[k], 40);
    lv_label_set_text(km_chev[k], k ? LV_SYMBOL_RIGHT : LV_SYMBOL_LEFT);
  }
  lv_obj_add_flag(km_root, LV_OBJ_FLAG_HIDDEN);
}

static void km_hide(lv_obj_t *o, bool hide) {
  if (hide) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// The set changed: icons, positions, fallback letters
static void km_layout_set() {
  const float R = LCD_W / 2 - 4, ring = R * 0.76f;
  int n = km->n ? km->n : 1;
  for (int i = 0; i < KM_MAX; i++) {
    bool on = i < km->n;
    KmSlot &s = km->s[i];
    float ang = (-90.0f + i * 360.0f / n) * 0.01745329f;
    int x = (int)lroundf(ring * cosf(ang)), y = (int)lroundf(ring * sinf(ang));
    bool icon = on && (s.flags & 2);
    if (icon) {
      s.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
      s.dsc.header.cf = LV_COLOR_FORMAT_A8;
      s.dsc.header.w = KM_ICON;
      s.dsc.header.h = KM_ICON;
      s.dsc.header.stride = KM_ICON;
      s.dsc.data = s.a8;
      s.dsc.data_size = sizeof s.a8;
      lv_image_cache_drop(&s.dsc);
      lv_image_set_src(km_icon[i], &s.dsc);
      lv_obj_align(km_icon[i], LV_ALIGN_CENTER, x, y);
    }
    km_hide(km_icon[i], !icon);
    if (on && !icon) {                // no icon font on the PC: first letter of the label
      char first[8] = {0};
      int len = 1;
      uint8_t c = (uint8_t)s.label[0];
      if (c >= 0xF0) len = 4; else if (c >= 0xE0) len = 3; else if (c >= 0xC0) len = 2;
      memcpy(first, s.label, len);
      lv_label_set_text(km_char[i], first);
      lv_obj_align(km_char[i], LV_ALIGN_CENTER, x, y);
    }
    km_hide(km_char[i], !(on && !icon));
  }
  lv_label_set_text(km_name, km->name);
  lv_obj_align(km_name, LV_ALIGN_CENTER, 0, -(int)(R * 0.36f));
}

static void km_render() {
  if (!km_root) km_build();
  if (!km_root) return;
  bool show = cur_kind() == MODE_AGENT && !menu && !bt_ov && km_live() && km_st != 0 &&
              km_st_sid == km->sid && km_complete();
  if (show != km_shown) {
    km_shown = show;
    fx_menu(show);                    // soft rim glow while the menu is open
    km_hide(km_root, !show);
    if (show) lv_obj_move_foreground(km_root);
  }
  if (!show) return;
  if (km_set_dirty) { km_layout_set(); km_set_dirty = false; }
  const float R = LCD_W / 2 - 4;
  const int n = km->n;
  const int sel = km_sel < n ? km_sel : 0;
  const KmSlot &s = km->s[sel];
  bool adjust = km_st == 2;
  // ring: wedge + rim arc on the selected slot (menu), thin full ring + turned side (adjust)
  km_hide(km_wedge, adjust);
  km_hide(km_rim, adjust);
  km_hide(km_adj_ring, !adjust);
  for (int i = 0; i < n; i++) {
    lv_obj_set_style_image_recolor(km_icon[i], lv_color_hex(i == sel ? 0xFFFFFF : KM_ICON_C), 0);
    lv_obj_set_style_text_color(km_char[i], lv_color_hex(i == sel ? 0xFFFFFF : KM_ICON_C), 0);
    km_hide(km_icon[i], adjust || !(km->s[i].flags & 2));
    km_hide(km_char[i], adjust || (km->s[i].flags & 2));
  }
  if (!adjust) {
    float step = 360.0f / n, gap = step * 0.08f < 4 ? step * 0.08f : 4;
    float c = -90.0f + sel * step;
    int a0 = (int)lroundf(c - step / 2 + gap), a1 = (int)lroundf(c + step / 2 - gap);
    a0 = (a0 + 720) % 360;
    a1 = (a1 + 720) % 360;
    lv_arc_set_angles(km_wedge, a0, a1);
    lv_arc_set_angles(km_rim, a0, a1);
  }
  int flash = (km_bits & 2) ? 1 : (km_bits & 4) ? -1 : 0;
  km_hide(km_adj_flash, !(adjust && flash));
  if (adjust && flash) {
    if (flash > 0) lv_arc_set_angles(km_adj_flash, 280, 80);   // right half = clockwise
    else           lv_arc_set_angles(km_adj_flash, 100, 260);
  }
  for (int k = 0; k < 2; k++) {
    km_hide(km_chev[k], !adjust);
    lv_obj_align(km_chev[k], LV_ALIGN_CENTER, (k ? 1 : -1) * (int)(R * 0.74f), 0);
    lv_obj_set_style_text_color(km_chev[k], lv_color_hex(adjust && flash == (k ? 1 : -1) ? 0xFFFFFF : KM_ICON_C), 0);
  }
  // centre: set name, icon (or letter), label, keys
  lv_obj_align(km_name, LV_ALIGN_CENTER, 0, -(int)(R * (adjust ? 0.42f : 0.36f)));
  bool icon = s.flags & 2;
  if (icon) {
    lv_image_set_src(km_cicon, &s.dsc);
    lv_obj_align(km_cicon, LV_ALIGN_CENTER, 0, -(int)(R * 0.14f));
  } else {
    char first[8] = {0};
    int len = 1;
    uint8_t c0 = (uint8_t)s.label[0];
    if (c0 >= 0xF0) len = 4; else if (c0 >= 0xE0) len = 3; else if (c0 >= 0xC0) len = 2;
    memcpy(first, s.label, len);
    lv_label_set_text(km_cchar, first);
    lv_obj_set_style_text_font(km_cchar, c0 >= 0x80 ? &font_kr20 : &lv_font_montserrat_24, 0);
    lv_obj_align(km_cchar, LV_ALIGN_CENTER, 0, -(int)(R * 0.14f));
  }
  km_hide(km_cicon, !icon);
  km_hide(km_cchar, icon);
  lv_label_set_text(km_label, s.label);
  lv_obj_align(km_label, LV_ALIGN_CENTER, 0, (int)(R * 0.10f));
  lv_label_set_text(km_hint, s.hint);
  lv_obj_align(km_hint, LV_ALIGN_CENTER, 0, (int)(R * 0.27f));
}

// From loop: BLE reports, redraw on change, ask for the set when it is missing
static void km_tick() {
  if (!km) return;
  km_drain_ble();
  bool want_show = cur_kind() == MODE_AGENT && km_live() && km_st != 0;
  if (km_dirty || want_show != km_shown || (km_shown && !km_live())) {
    km_dirty = false;
    km_render();
  }
  // Radial with a listening agent but no (matching, complete) set -> ask. Rate limited; an agent that never
  // answers (older version) gets 4 requests per visit to Radial, then none
  bool radial = cur_kind() == MODE_AGENT;
  if (radial && !km_was_radial) km_req_n = 0;
  km_was_radial = radial;
  bool stale = !km_st_t || millis() - km_st_t > KM_LIVE_MS;
  if (radial && agent_alive() && millis() - km_req_t > KM_REQ_MS && km_req_n < 4 &&
      (!km->hdr || (!stale && km_st_sid != km->sid) || !km_complete() || stale)) {
    km_req_t = millis();
    km_req_n++;
    agent_send(AGENT_EV_MENU_REQ, 0);
  }
}
