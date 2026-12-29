// hong-custom: rim glow effects, composited over what LVGL drew (tr_shadow) and sent as partial updates.
//  - turn glow: an iridescent light runs along the rim in the direction the knob is turned
//  - run ring:  green ring when a PC menu slot ran, red when it could not (no agent / key send failed)
//  - menu glow: a soft iridescent glow circles the rim while the PC menu is open on the knob
// Only the outer ring of the glass (FX_W px) is computed. Each frame the strips that contain ring pixels are
// rebuilt from tr_shadow + glow and sent; LVGL's own flushes get the same glow added (fx_post) so nothing
// flickers when LVGL redraws under a running effect. Needs transition.h (tr_shadow, tr_buf, tr_span).
#pragma once

#define FX_W          30            // ring width (px)
#define FX_FRAME_MS   30
#define FX_R          (LCD_W / 2)

static uint8_t *fx_ang = NULL;      // per pixel: angle 0..255 (0 = right, clockwise), PSRAM
static uint8_t *fx_rad = NULL;      // per pixel: distance from the centre, capped at 255
static int16_t fx_xo[LCD_H];        // per row: outer half width of the ring (-1 = row outside the glass)
static int16_t fx_xi[LCD_H];        // per row: inner half width (-1 = the inner circle does not reach this row)
static uint8_t fx_w[256];           // radial weight by distance (0 inside the ring)
static bool fx_ok = false;
enum { FX_EN_TURN = 1, FX_EN_RING = 2, FX_EN_MENU = 4, FX_EN_FACE = 8 };
static uint8_t fx_en = FX_EN_TURN | FX_EN_RING | FX_EN_MENU | FX_EN_FACE;   // setting (NVS "glow"), from the PC settings window

// effect state (loop task only)
static float fx_turn_amp = 0, fx_turn_pos = 0, fx_turn_vel = 0;   // turn glow
static uint32_t fx_ring_t = 0;      // run ring start
static uint32_t fx_ring_col = 0;
static float fx_menu_amp = 0;       // menu glow (eases in/out)
static bool fx_menu_on = false;
static float fx_face_amp = 0;       // idle face (cat): slow breathing glow
static bool fx_face_on = false;
#define FX_FACE_FRAME_MS 70         // the breathing glow needs fewer frames (less CPU while idle)
static uint32_t fx_last_t = 0;
static bool fx_was_active = false;
static float fx_phase = 0;
// per frame tables
static uint8_t fx_c[256][3];        // glow colour by angle (already scaled by amplitude)
static bool fx_lit = false;         // this frame has any glow

static void fx_init() {
  fx_ang = (uint8_t *)heap_caps_malloc(LCD_W * LCD_H, MALLOC_CAP_SPIRAM);
  fx_rad = (uint8_t *)heap_caps_malloc(LCD_W * LCD_H, MALLOC_CAP_SPIRAM);
  if (!fx_ang || !fx_rad || !tr_shadow) { DLog.println("[fx] no PSRAM - effects off"); return; }
  const float c = (LCD_W - 1) / 2.0f;
  for (int y = 0; y < LCD_H; y++)
    for (int x = 0; x < LCD_W; x++) {
      float dx = x - c, dy = y - c;
      float a = atan2f(dy, dx);                       // screen y down -> clockwise
      if (a < 0) a += 6.2831853f;
      fx_ang[y * LCD_W + x] = (uint8_t)((int)(a * 256.0f / 6.2831853f) & 255);
      float r = sqrtf(dx * dx + dy * dy);
      fx_rad[y * LCD_W + x] = r > 255 ? 255 : (uint8_t)r;
    }
  for (int y = 0; y < LCD_H; y++) {
    float dy = fabsf(y - c);
    float ro = FX_R, ri = FX_R - FX_W;
    fx_xo[y] = dy < ro ? (int16_t)ceilf(sqrtf(ro * ro - dy * dy)) : -1;
    fx_xi[y] = dy < ri ? (int16_t)floorf(sqrtf(ri * ri - dy * dy)) : -1;
  }
  // weight: strongest 3 px inside the edge, fading inward like light leaking through glass
  for (int r = 0; r < 256; r++) {
    float d = (FX_R - 2.5f) - r;                      // distance inward from the bright line
    float w = 0;
    if (r <= FX_R && r >= FX_R - FX_W) w = d < 0 ? expf(-d * d / 4.0f) : expf(-d / 9.0f);
    fx_w[r] = (uint8_t)(w * 255);
  }
  fx_ok = true;
}

// iridescent palette (like the video): blue -> cyan white -> violet -> orange -> blue
static void fx_palette(float t, float &r, float &g, float &b) {
  static const float P[5][3] = {{40, 90, 255}, {190, 225, 255}, {170, 80, 255}, {255, 140, 50}, {40, 90, 255}};
  t -= floorf(t);
  float f = t * 4;
  int i = (int)f;
  f -= i;
  r = P[i][0] + (P[i + 1][0] - P[i][0]) * f;
  g = P[i][1] + (P[i + 1][1] - P[i][1]) * f;
  b = P[i][2] + (P[i + 1][2] - P[i][2]) * f;
}

// public triggers
static void fx_turn(int32_t steps) {
  if (!fx_ok || !steps || !(fx_en & FX_EN_TURN)) return;
  float v = steps > 0 ? 1.0f : -1.0f;
  fx_turn_vel = v * 0.9f;                                             // revolutions per second
  fx_turn_amp = fx_turn_amp + 0.5f * (steps > 0 ? steps : -steps);
  if (fx_turn_amp > 1.0f) fx_turn_amp = 1.0f;
}
static void fx_ring(bool ok) {
  if (!fx_ok || !(fx_en & FX_EN_RING)) return;
  fx_ring_t = millis() | 1;
  fx_ring_col = ok ? 0x28DC78 : 0xFF3428;
}
static void fx_menu(bool on) { fx_menu_on = on && (fx_en & FX_EN_MENU); }
static void fx_face(bool on) { fx_face_on = on && (fx_en & FX_EN_FACE); }

static bool fx_active() {
  return fx_ok && (fx_turn_amp > 0.01f || fx_ring_t || fx_menu_amp > 0.01f || fx_menu_on || fx_face_on || fx_face_amp > 0.01f);
}

// one frame of tables from the effect state
static void fx_prepare(uint32_t now) {
  float dt = fx_last_t ? (now - fx_last_t) / 1000.0f : 0.03f;
  if (dt > 0.1f) dt = 0.1f;
  fx_last_t = now;
  fx_phase += dt * 0.25f;
  // turn glow: moves while turning, fades 0.7 s after the last detent
  fx_turn_pos += fx_turn_vel * dt;
  fx_turn_vel *= expf(-dt * 3.0f);
  fx_turn_amp *= expf(-dt * 3.2f);
  if (fx_turn_amp < 0.01f) fx_turn_amp = 0;
  // menu glow eases in / out
  float target = fx_menu_on ? 0.75f : 0;
  fx_menu_amp += (target - fx_menu_amp) * (1 - expf(-dt * 5.0f));
  if (!fx_menu_on && fx_menu_amp < 0.01f) fx_menu_amp = 0;
  // face glow: fades in over ~1.5 s, then breathes (period 5 s)
  float ftarget = fx_face_on ? 1.0f : 0;
  fx_face_amp += (ftarget - fx_face_amp) * (1 - expf(-dt * (fx_face_on ? 1.5f : 6.0f)));
  if (!fx_face_on && fx_face_amp < 0.01f) fx_face_amp = 0;
  float breath = fx_face_amp * (0.50f + 0.30f * sinf(now * 0.0012566f));   // 2*pi/5000
  // run ring: rises 80 ms, holds, fades by 650 ms
  float ring = 0;
  if (fx_ring_t) {
    int32_t el = (int32_t)(now - fx_ring_t);         // fx_ring_t = millis() | 1 can be 1 ms ahead
    if (el < 0) el = 0;
    if (el > 650) fx_ring_t = 0;
    else ring = el < 80 ? el / 80.0f : 1.0f - (el - 80) / 570.0f;
  }
  float rr = ((fx_ring_col >> 16) & 255), rg = ((fx_ring_col >> 8) & 255), rb = (fx_ring_col & 255);
  fx_lit = false;
  for (int a = 0; a < 256; a++) {
    float ang = a / 256.0f;                            // 0..1 around, clockwise from 3 o'clock
    float r = 0, g = 0, b = 0, pr, pg, pb;
    if (fx_turn_amp > 0) {                             // a bright lobe at the turn position + a faint full ring
      float d = ang - (fx_turn_pos - floorf(fx_turn_pos));
      d -= roundf(d);                                  // -0.5..0.5
      float lobe = expf(-d * d / (2 * 0.07f * 0.07f));
      float k = fx_turn_amp * (0.15f + 1.6f * lobe);
      fx_palette(ang + fx_turn_pos * 0.5f + fx_phase, pr, pg, pb);
      r += pr * k; g += pg * k; b += pb * k;
    }
    if (fx_menu_amp > 0) {                             // two soft lobes circling slowly
      float p = fx_phase * 2.0f;
      float d1 = ang - (p - floorf(p)); d1 -= roundf(d1);
      float d2 = ang - (p + 0.5f - floorf(p + 0.5f)); d2 -= roundf(d2);
      float k = fx_menu_amp * (0.30f + 0.9f * (expf(-d1 * d1 / 0.02f) + 0.7f * expf(-d2 * d2 / 0.02f)));
      fx_palette(ang + fx_phase, pr, pg, pb);
      r += pr * k; g += pg * k; b += pb * k;
    }
    if (fx_face_amp > 0) {                             // one wide lobe drifting slowly around + a soft full ring
      float p = fx_phase * 0.6f;
      float d = ang - (p - floorf(p)); d -= roundf(d);
      float k = breath * (0.55f + 0.8f * expf(-d * d / 0.05f));
      fx_palette(ang + fx_phase * 0.5f, pr, pg, pb);   // whole turns of ang only: no seam at 3 o'clock
      r += pr * k; g += pg * k; b += pb * k;
    }
    if (ring > 0) { r += rr * ring; g += rg * ring; b += rb * ring; }
    fx_c[a][0] = r > 255 ? 255 : (uint8_t)r;
    fx_c[a][1] = g > 255 ? 255 : (uint8_t)g;
    fx_c[a][2] = b > 255 ? 255 : (uint8_t)b;
    if (fx_c[a][0] | fx_c[a][1] | fx_c[a][2]) fx_lit = true;
  }
}

// glow over one little-endian RGB565 pixel
static inline uint16_t fx_px(uint16_t p, int idx) {
  uint32_t w = fx_w[fx_rad[idx]];
  if (!w) return p;
  const uint8_t *c = fx_c[fx_ang[idx]];
  uint32_t r = ((p >> 11) & 31) + ((c[0] * w) >> 11);  // 255*255>>11 = 31
  uint32_t g = ((p >> 5) & 63) + ((c[1] * w) >> 10);
  uint32_t b = (p & 31) + ((c[2] * w) >> 11);
  if (r > 31) r = 31;
  if (g > 63) g = 63;
  if (b > 31) b = 31;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

// flush_cb: add the glow to an LVGL area before it goes to the panel (little-endian pixels)
static void fx_post(const lv_area_t *a, uint8_t *px) {
  if (!fx_was_active || !fx_lit) return;
  int w = lv_area_get_width(a);
  uint16_t *p = (uint16_t *)px;
  for (int y = a->y1; y <= a->y2; y++, p += w) {
    if (y < 0 || y >= LCD_H || fx_xo[y] < 0) continue;
    const int cx = LCD_W / 2;
    int o0 = cx - fx_xo[y], o1 = cx + fx_xo[y] - 1;
    int i0 = fx_xi[y] < 0 ? LCD_W : cx - fx_xi[y], i1 = fx_xi[y] < 0 ? -1 : cx + fx_xi[y] - 1;
    for (int x = a->x1; x <= a->x2; x++) {
      if (x < o0 || x > o1 || (x >= i0 && x <= i1)) continue;
      p[x - a->x1] = fx_px(p[x - a->x1], y * LCD_W + x);
    }
  }
}

// send one rectangle from tr_shadow + glow (panel byte order) through buffer b
static void fx_send_rect(int b, uint32_t *buf_idx, int x0, int y0, int x1, int y1) {
  x0 &= ~1; y0 &= ~1; x1 |= 1; y1 |= 1;              // panel: even start, odd end
  if (x0 < 0) x0 = 0;
  if (x1 > LCD_W - 1) x1 = LCD_W - 1;
  uint32_t w0 = millis();
  while ((int32_t)(tr_done_n - buf_idx[b]) < 0 && millis() - w0 < 100) taskYIELD();
  uint16_t *dst = tr_buf[b];
  const int w = x1 - x0 + 1;
  for (int y = y0; y <= y1; y++) {
    const uint16_t *src = tr_shadow + y * LCD_W;
    uint16_t *d = dst + (y - y0) * w;
    for (int x = x0; x <= x1; x++) {
      uint16_t p = fx_lit ? fx_px(src[x], y * LCD_W + x) : src[x];
      d[x - x0] = (uint16_t)((p << 8) | (p >> 8));
    }
  }
  esp_lcd_panel_draw_bitmap(panel, x0, y0, x1 + 1, y1 + 1, dst);
  buf_idx[b] = ++tr_issued_n;
}

// From loop (after lv_timer_handler): next effect frame when one is due
static void fx_tick(bool screen_on) {
  if (!fx_ok || tr_hold || tr_pending) return;
  bool act = screen_on && fx_active();
  uint32_t now = millis();
  if (!act && !fx_was_active) return;
  bool only_face = fx_face_amp > 0.01f && fx_turn_amp <= 0.01f && !fx_ring_t && fx_menu_amp <= 0.01f && !fx_menu_on;
  if (act && now - fx_last_t < (only_face ? FX_FACE_FRAME_MS : FX_FRAME_MS)) return;
  if (act) fx_prepare(now);
  else fx_lit = false;                               // last frame: clean rim from tr_shadow
  // LVGL's transfers must be finished before its buffers are borrowed
  uint32_t w0 = millis();
  while ((int32_t)(tr_done_n - tr_issued_n) < 0 && millis() - w0 < 100) taskYIELD();
  uint32_t buf_idx[2] = {tr_issued_n, tr_issued_n};
  int b = 0;
  const int cx = LCD_W / 2;
  // rows in strips of TR_STRIP: the whole ring span where the inner circle does not reach, else two side pieces
  for (int y0 = 0; y0 < LCD_H; y0 += TR_STRIP) {
    int y1 = y0 + TR_STRIP - 1;
    int xo = 0, xi = LCD_W;                            // widest outer, narrowest inner half width in this strip
    for (int y = y0; y <= y1; y++) {
      if (fx_xo[y] > xo) xo = fx_xo[y];
      int v = fx_xi[y] < 0 ? 0 : fx_xi[y];
      if (v < xi) xi = v;
    }
    if (xo <= 0) continue;
    if (xi < 24) {                                     // ring covers (nearly) the whole strip
      fx_send_rect(b, buf_idx, cx - xo, y0, cx + xo - 1, y1); b ^= 1;
    } else {
      fx_send_rect(b, buf_idx, cx - xo, y0, cx - xi + 1, y1); b ^= 1;
      fx_send_rect(b, buf_idx, cx + xi - 2, y0, cx + xo - 1, y1); b ^= 1;
    }
  }
  w0 = millis();
  while ((int32_t)(tr_done_n - tr_issued_n) < 0 && millis() - w0 < 100) taskYIELD();
  fx_was_active = act;
  if (!act) fx_last_t = 0;
}
