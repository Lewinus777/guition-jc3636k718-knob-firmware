// hong-custom: mode change animation (rotate / zoom), drawn straight to the panel.
//
// How it works (no LVGL canvases):
// - flush_cb keeps a copy of everything LVGL sends to the panel in a PSRAM frame (tr_shadow), so the
//   outgoing page is always at hand without an extra render.
// - tr_begin() copies that frame to tr_old and holds the panel: LVGL keeps drawing, but only into tr_shadow.
// - tr_run() (from loop, after lv_timer_handler) forces one full redraw into tr_shadow = the incoming page,
//   then draws the frames itself: each frame is cut into strips of 24 rows, only the part of each strip that
//   lies inside the round glass is computed and sent, and the next strip is computed while the previous one
//   is still on its way to the panel (two DMA buffers - LVGL's own, idle while this runs).
// The knob keeps counting (esp_timer); the animation blocks loop() for its length only (~0.4 s).
#pragma once

enum TrEffect : uint8_t { TR_OFF = 0, TR_SLIDE = 1, TR_ROTATE = 2, TR_FLIP = 3, TR_ZOOM = 5 };   // same numbers as the javara999 fork's settings
#define TR_SLIDE_MS    320
#define TR_FLIP_MS     440
#define TR_FLIP_D      700.0f       // eye distance for the flip perspective (px)
#define TR_ROTATE_MS   380
#define TR_ZOOM_MS     420
#define TR_ROTATE_DEG  50
#define TR_STRIP       24                   // rows per strip = LVGL draw buffer height

static uint8_t tr_effect = TR_ROTATE;       // setting (NVS "anim")
static uint16_t *tr_shadow = NULL;          // what the panel shows (or would show), little-endian RGB565
static uint16_t *tr_old = NULL;             // outgoing page
static uint16_t *tr_buf[2] = {NULL, NULL};  // LVGL's DMA draw buffers, borrowed while animating
static volatile bool tr_hold = false;       // true = flush_cb copies to tr_shadow only, panel untouched
static bool tr_pending = false;
static int8_t tr_dir = 1;
static volatile uint32_t tr_done_n = 0;     // finished panel transfers (on_trans_done)
static uint32_t tr_issued_n = 0;            // panel transfers started (LVGL's and ours; loop task only)
static uint16_t tr_span[LCD_H / TR_STRIP][2];   // x range inside the glass for each strip (even start, odd end)
static uint32_t tr_stat_frames = 0, tr_stat_ms = 0;

static void tr_init() {
  const size_t bytes = LCD_W * LCD_H * 2;
  tr_shadow = (uint16_t *)heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM);
  tr_old = (uint16_t *)heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM);
  if (!tr_shadow || !tr_old) {
    DLog.println("[anim] no PSRAM - animations off");
    if (tr_shadow) heap_caps_free(tr_shadow);
    if (tr_old) heap_caps_free(tr_old);
    tr_shadow = tr_old = NULL;
    return;
  }
  const int r = LCD_W / 2;
  for (int s = 0; s < LCD_H / TR_STRIP; s++) {
    int y0 = s * TR_STRIP, y1 = y0 + TR_STRIP - 1;
    int dy = (y1 < r) ? r - y1 : (y0 > r ? y0 - r : 0);   // row of the strip nearest the centre line
    int half = dy >= r ? 0 : (int)ceilf(sqrtf((float)(r * r - dy * dy))) + 2;
    int x0 = r - half, x1 = r + half - 1;
    if (x0 < 0) x0 = 0;
    if (x1 > LCD_W - 1) x1 = LCD_W - 1;
    tr_span[s][0] = x0 & ~1;
    tr_span[s][1] = x1 | 1;
  }
}

// called from flush_cb with the LVGL area (pixels still little-endian)
static inline void tr_shadow_copy(const lv_area_t *a, const uint8_t *px) {
  if (!tr_shadow || a->x1 < 0 || a->x2 >= LCD_W) return;
  int w = lv_area_get_width(a);
  const uint16_t *src = (const uint16_t *)px;
  for (int y = a->y1; y <= a->y2; y++, src += w)
    if (y >= 0 && y < LCD_H) memcpy(tr_shadow + y * LCD_W + a->x1, src, w * 2);
}

// Start an animation: the current panel content is the outgoing page. Call before (or right after) the mode
// change, in the same loop pass; the frames run at the end of this loop pass.
static void tr_begin(int8_t dir) {
  if (tr_effect == TR_OFF || !tr_shadow || !tr_buf[0] || tr_pending) return;
  memcpy(tr_old, tr_shadow, LCD_W * LCD_H * 2);
  tr_dir = dir >= 0 ? 1 : -1;
  tr_hold = true;
  tr_pending = true;
}

// RGB565 blend, a = 0..32 (weight of y)
static inline uint16_t tr_mix(uint16_t x, uint16_t y, uint32_t a) {
  uint32_t ex = (x | ((uint32_t)x << 16)) & 0x07E0F81Fu;
  uint32_t ey = (y | ((uint32_t)y << 16)) & 0x07E0F81Fu;
  uint32_t m = ((ex * (32 - a) + ey * a) >> 5) & 0x07E0F81Fu;
  return (uint16_t)(m | (m >> 16));
}
static inline uint16_t tr_dim(uint16_t x, uint32_t a) {          // x * a / 32
  uint32_t ex = (x | ((uint32_t)x << 16)) & 0x07E0F81Fu;
  uint32_t m = ((ex * a) >> 5) & 0x07E0F81Fu;
  return (uint16_t)(m | (m >> 16));
}
static inline uint16_t tr_px(const uint16_t *f, int32_t u, int32_t v) {   // 16.16 sample, outside = black
  uint32_t x = (uint32_t)((u + 0x8000) >> 16), y = (uint32_t)((v + 0x8000) >> 16);
  return (x < LCD_W && y < LCD_H) ? f[y * LCD_W + x] : 0;
}
static inline float tr_ease(float t) { return t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; }

// One strip of one frame into dst (panel byte order). e = eased progress 0..1
static void tr_strip(uint16_t *dst, int s, float e) {
  const int y0 = s * TR_STRIP, x0 = tr_span[s][0], x1 = tr_span[s][1], w = x1 - x0 + 1;
  const int32_t c = LCD_W / 2;
  const uint16_t *A = tr_old, *B = tr_shadow;
  if (tr_effect == TR_SLIDE) {
    // vertical slide: forward (+1) = the old page moves up, the new one comes from below; backward = the reverse
    const int off = (int)lroundf(e * LCD_H);
    for (int r = 0; r < TR_STRIP; r++) {
      int y = y0 + r;
      int sy = tr_dir > 0 ? y + off : y - off;           // row of the combined (old over new) strip
      const uint16_t *src;
      if (tr_dir > 0) src = sy < LCD_H ? A + sy * LCD_W : B + (sy - LCD_H) * LCD_W;
      else            src = sy >= 0 ? A + sy * LCD_W : B + (sy + LCD_H) * LCD_W;
      uint16_t *d = dst + r * w;
      for (int x = 0; x < w; x++) { uint16_t p = src[x0 + x]; d[x] = (uint16_t)((p << 8) | (p >> 8)); }
    }
  } else if (tr_effect == TR_FLIP) {
    // 3D flip about the horizontal axis: the old page turns away (0..90 deg), the new one turns in (90..0).
    // Inverse perspective per screen row: page row v = ys*D / (D*cos - ys*sin), x scale s = D / (D + v*sin)
    const float th = e * 3.14159265f;
    const bool second = th > 1.5707963f;
    const float a = second ? th - 3.14159265f : th;      // second half: the new page from -90 to 0
    const float ca = cosf(a), sa = -sinf(a) * tr_dir;   // swipe up: the top edge tips toward you and over
    const uint16_t *P = second ? B : A;
    const uint32_t shade = (uint32_t)(32.0f * (0.35f + 0.65f * fabsf(ca)) + 0.5f);
    for (int r = 0; r < TR_STRIP; r++) {
      uint16_t *d = dst + r * w;
      float ys = (float)(y0 + r) - (LCD_H - 1) / 2.0f;
      float den = TR_FLIP_D * ca - ys * sa;
      float v = den > 1.0f ? ys * TR_FLIP_D / den : 1e9f;
      if (fabsf(v) > LCD_H / 2.0f) { memset(d, 0, w * 2); continue; }   // outside the turned page
      float s = TR_FLIP_D / (TR_FLIP_D + v * sa);
      int sy = (int)lroundf(v + (LCD_H - 1) / 2.0f);
      if (sy < 0) sy = 0;
      if (sy >= LCD_H) sy = LCD_H - 1;
      const uint16_t *row = P + sy * LCD_W;
      int32_t step = (int32_t)(65536.0f / s);
      int32_t u = (int32_t)(((x0 - (LCD_W - 1) / 2.0f) / s + (LCD_W - 1) / 2.0f) * 65536.0f);
      for (int x = 0; x < w; x++, u += step) {
        int32_t sx = (u + 0x8000) >> 16;
        uint16_t p = ((uint32_t)sx < LCD_W) ? tr_dim(row[sx], shade) : 0;
        d[x] = (uint16_t)((p << 8) | (p >> 8));
      }
    }
  } else if (tr_effect == TR_ZOOM) {
    // outgoing page shrinks into the depth and fades out, incoming page comes forward from 70 % and fades in.
    // dir +1 = forward (in), -1 = backward (the reverse movement)
    float ko = tr_dir > 0 ? 1.0f - 0.45f * e : 1.0f + 0.45f * e;          // outgoing scale
    float kn = tr_dir > 0 ? 0.70f + 0.30f * e : 1.45f - 0.45f * e;         // incoming scale
    int32_t so = (int32_t)(65536.0f / ko), sn = (int32_t)(65536.0f / kn);  // source step per screen pixel
    uint32_t an = (uint32_t)(e * 32.0f + 0.5f);
    uint32_t bo = (uint32_t)((1.0f - e) * 32.0f + 0.5f);                   // outgoing brightness
    for (int r = 0; r < TR_STRIP; r++) {
      int32_t dy = y0 + r - c;
      int32_t vo = (c << 16) + dy * so, vn = (c << 16) + dy * sn;
      int32_t uo = (c << 16) + (x0 - c) * so, un = (c << 16) + (x0 - c) * sn;
      uint16_t *d = dst + r * w;
      for (int x = 0; x < w; x++, uo += so, un += sn) {
        uint16_t a = tr_dim(tr_px(A, uo, vo), bo);
        uint16_t b = tr_px(B, un, vn);
        uint16_t p = tr_mix(a, b, an);
        d[x] = (uint16_t)((p << 8) | (p >> 8));
      }
    }
  } else {   // TR_ROTATE: both pages turn together like a disc, cross-fading in the middle of the turn
    const float k = 0.01745329f * TR_ROTATE_DEG * tr_dir;
    float ao = k * e, an_ = k * (e - 1.0f);
    int32_t oc = (int32_t)(cosf(ao) * 65536), os = (int32_t)(sinf(ao) * 65536);
    int32_t nc = (int32_t)(cosf(an_) * 65536), ns = (int32_t)(sinf(an_) * 65536);
    int32_t mix = (int32_t)((e - 0.25f) * 2.0f * 32.0f);
    if (mix < 0) mix = 0;
    if (mix > 32) mix = 32;
    for (int r = 0; r < TR_STRIP; r++) {
      int32_t dy = y0 + r - c, dx = x0 - c;
      // inverse rotation: source = R(-angle) * (p - c) + c
      int32_t uo = (c << 16) + dx * oc + dy * os, vo = (c << 16) - dx * os + dy * oc;
      int32_t un = (c << 16) + dx * nc + dy * ns, vn = (c << 16) - dx * ns + dy * nc;
      uint16_t *d = dst + r * w;
      if (mix == 0) {
        for (int x = 0; x < w; x++, uo += oc, vo -= os) { uint16_t p = tr_px(A, uo, vo); d[x] = (uint16_t)((p << 8) | (p >> 8)); }
      } else if (mix == 32) {
        for (int x = 0; x < w; x++, un += nc, vn -= ns) { uint16_t p = tr_px(B, un, vn); d[x] = (uint16_t)((p << 8) | (p >> 8)); }
      } else {
        for (int x = 0; x < w; x++, uo += oc, vo -= os, un += nc, vn -= ns) {
          uint16_t p = tr_mix(tr_px(A, uo, vo), tr_px(B, un, vn), (uint32_t)mix);
          d[x] = (uint16_t)((p << 8) | (p >> 8));
        }
      }
    }
  }
}

// Run a pending animation. From loop() right after lv_timer_handler().
static void tr_run() {
  if (!tr_pending) return;
  tr_pending = false;
  // the incoming page: one full redraw, into tr_shadow only
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(disp);
  const uint32_t dur = tr_effect == TR_ZOOM ? TR_ZOOM_MS : tr_effect == TR_SLIDE ? TR_SLIDE_MS : tr_effect == TR_FLIP ? TR_FLIP_MS : TR_ROTATE_MS;
  {                                                 // LVGL's last transfers must be done before its buffers are borrowed
    uint32_t w0 = millis();
    while ((int32_t)(tr_done_n - tr_issued_n) < 0 && millis() - w0 < 200) taskYIELD();
  }
  uint32_t buf_idx[2] = {tr_issued_n, tr_issued_n};   // transfer number that last used each buffer
  uint32_t frames = 0;
  const uint32_t t0 = millis();
  for (;;) {
    uint32_t el = millis() - t0;
    float t = el >= dur ? 1.0f : (float)el / dur;
    float e = tr_ease(t);
    for (int st = 0; st < LCD_H / TR_STRIP; st++) {
      const int b = st & 1;
      {                                             // wait until buffer b's previous transfer is done
        const uint32_t w0 = millis();
        while ((int32_t)(tr_done_n - buf_idx[b]) < 0 && millis() - w0 < 100) taskYIELD();
      }
      tr_strip(tr_buf[b], st, e);
      const int y0 = st * TR_STRIP;
      esp_lcd_panel_draw_bitmap(panel, tr_span[st][0], y0, tr_span[st][1] + 1, y0 + TR_STRIP, tr_buf[b]);
      buf_idx[b] = ++tr_issued_n;
    }
    frames++;
    if (t >= 1.0f) break;
  }
  {                                                 // let the last strips finish before LVGL takes its buffers back
    uint32_t w0 = millis();
    while ((int32_t)(tr_done_n - tr_issued_n) < 0 && millis() - w0 < 200) taskYIELD();
  }
  tr_hold = false;
  // the last frame = the incoming page inside the glass (corners outside it are never visible)
  uint32_t ms = millis() - t0;
  tr_stat_frames = frames;
  tr_stat_ms = ms;
  static const char *names[] = {"off", "slide", "rotate", "flip", "?", "zoom"};
  DLog.printf("[anim] %s %d: %lu frames in %lu ms (%.1f fps)\n", names[tr_effect <= 5 ? tr_effect : 4], tr_dir,
              (unsigned long)frames, (unsigned long)ms, ms ? frames * 1000.0f / ms : 0.0f);
}
