// SPDX-License-Identifier: GPL-3.0-only
#include "column_dial.h"

#if PBL_TOUCH

#include "column_dial_calc.h"

static Layer *s_layer;
static ColumnDialCallback s_callback;
static bool s_enabled;
static ColumnDial s_dial;

// ---- drawing ----

#define READOUT_DIGIT_W 13
#define READOUT_COLON_W 7

// GOTHIC reserves headroom above the digits, so a measured box sits low when
// centered. `rise` lifts it back to the optical middle.
static void draw_centered(GContext *ctx, const char *text, GRect box, const char *font_key, int rise) {
  GFont font = fonts_get_system_font(font_key);
  int h = graphics_text_layout_get_content_size(text, font, GRect(0, 0, 100, 60),
    GTextOverflowModeFill, GTextAlignmentCenter).h;
  graphics_draw_text(ctx, text, font,
    GRect(box.origin.x, box.origin.y + (box.size.h - h) / 2 - rise, box.size.w, h),
    GTextOverflowModeFill, GTextAlignmentCenter, NULL);
}

static void draw_digit(GContext *ctx, int digit, GRect box, const char *font_key, int rise) {
  char text[2] = { (char)('0' + digit), '\0' };
  draw_centered(ctx, text, box, font_key, rise);
}

static void draw_readout(GContext *ctx, int width) {
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, cd_cancel_armed(&s_dial) ? "Cancel" : "Duration",
    fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD), GRect(4, 2, width - 90, 26),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);

  int x = width - 4 - CD_COLS * READOUT_DIGIT_W - 2 * READOUT_COLON_W;
  for (int c = 0; c < CD_COLS; c++) {
    if (c == 1 || c == 3) {
      graphics_context_set_text_color(ctx, GColorBlack);
      draw_centered(ctx, ":", GRect(x, 4, READOUT_COLON_W, 23), FONT_KEY_GOTHIC_24_BOLD, 2);
      x += READOUT_COLON_W;
    }
    GRect box = GRect(x, 4, READOUT_DIGIT_W, 23);
    bool active = c == s_dial.col;
    if (active) {
      graphics_context_set_fill_color(ctx, GColorBlack);
      // The digit itself is at y 12-25: 2 px of padding above and below.
      graphics_fill_rect(ctx, GRect(x, 10, READOUT_DIGIT_W, 18), 2, GCornersAll);
    }
    graphics_context_set_text_color(ctx, active ? GColorWhite : GColorBlack);
    draw_digit(ctx, s_dial.digits[c], box, FONT_KEY_GOTHIC_24_BOLD, 2);
    x += READOUT_DIGIT_W;
  }
}

static void draw_column(GContext *ctx, int col) {
  int x, w;
  cd_col_span(col, &x, &w);
  bool active = col == s_dial.col;
  bool locked = col < s_dial.col;
  for (int r = 0; r < cd_row_count(col); r++) {
    int y, h;
    cd_row_span(r, &y, &h);
    GRect box = GRect(x, y, w, h);
    bool chosen = (active || locked) && r == s_dial.digits[col];
    if (chosen && active) {
      graphics_context_set_fill_color(ctx, GColorBlack);
      graphics_fill_rect(ctx, box, 3, GCornersAll);
      graphics_context_set_text_color(ctx, GColorWhite);
      draw_digit(ctx, r, box, FONT_KEY_GOTHIC_18_BOLD, 3);
    } else {
      // Locked digits stay black; the ones not chosen fade.
      graphics_context_set_text_color(ctx, active || chosen
        ? GColorBlack : PBL_IF_COLOR_ELSE(GColorLightGray, GColorBlack));
      draw_digit(ctx, r, box, active || chosen ? FONT_KEY_GOTHIC_18_BOLD : FONT_KEY_GOTHIC_18, 3);
    }
  }
  if (col > 0) {
    graphics_context_set_stroke_color(ctx, PBL_IF_COLOR_ELSE(GColorLightGray, GColorBlack));
    graphics_context_set_stroke_width(ctx, 1);
    graphics_draw_line(ctx, GPoint(x, CD_GRID_TOP), GPoint(x, CD_GRID_TOP + CD_GRID_H - 1));
  }
}

static void update_proc(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, b, 0, GCornerNone);

  // Band across the full width at the active row, visible beside the finger.
  int y, h;
  cd_row_span(s_dial.digits[s_dial.col], &y, &h);
  graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorPastelYellow, GColorWhite));
  graphics_fill_rect(ctx, GRect(0, y, b.size.w, h), 0, GCornerNone);

  for (int c = 0; c < CD_COLS; c++) { draw_column(ctx, c); }

  draw_readout(ctx, b.size.w);
}

// ---- touch ----

static const uint32_t CONFIRM_SEGMENTS[] = { 80 };
static const uint32_t CANCEL_SEGMENTS[] = { 40, 60, 40 };

static void vibrate(const uint32_t *segments, uint32_t count) {
  vibes_enqueue_custom_pattern((VibePattern){ .durations = segments, .num_segments = count });
}

static uint32_t clock_ms(void) {
  time_t s;
  uint16_t ms;
  time_ms(&s, &ms);
  return (uint32_t)s * 1000 + ms;   // wraps, which column_dial_calc handles
}

static void stop(void) {
  cd_reset(&s_dial);
  layer_set_hidden(s_layer, true);
}

static void handle_lift(const TouchEvent *event) {
  CdResult result = cd_touch_up(&s_dial, event->x, event->y, clock_ms());
  if (result == CD_NONE) { return; }
  ColumnDial done = s_dial;
  stop();
  if (result == CD_CANCELLED) { vibrate(CANCEL_SEGMENTS, ARRAY_LENGTH(CANCEL_SEGMENTS)); }
  if (result != CD_CONFIRMED) { return; }
  vibrate(CONFIRM_SEGMENTS, ARRAY_LENGTH(CONFIRM_SEGMENTS));
  // Last: the callback may lead to this dial being destroyed.
  if (s_callback) {
    s_callback(done.digits[0], done.digits[1] * 10 + done.digits[2],
               done.digits[3] * 10 + done.digits[4]);
  }
}

static void handle_move(const TouchEvent *event) {
  if (!s_dial.active) { return; }
  uint8_t col = s_dial.col;
  uint8_t digit = s_dial.digits[col];
  int crossings = cd_touch_move(&s_dial, event->x, event->y, clock_ms());
  // Most moves change nothing visible; skip the full-screen redraw for those.
  if (crossings > 0 || s_dial.digits[col] != digit) {
    layer_mark_dirty(s_layer);
  }
}

static void handle_touch(const TouchEvent *event, void *context) {
  (void)context;
  switch (event->type) {
    case TouchEvent_Touchdown:
      cd_touch_down(&s_dial, event->x, event->y, clock_ms());
      layer_set_hidden(s_layer, false);
      layer_mark_dirty(s_layer);
      break;
    case TouchEvent_PositionUpdate:
      handle_move(event);
      break;
    case TouchEvent_Liftoff:
      handle_lift(event);
      break;
  }
}

// ---- public ----

void column_dial_create(Layer *parent, ColumnDialCallback callback) {
  if (s_layer || !touch_service_is_enabled()) { return; }
  s_layer = layer_create(layer_get_bounds(parent));
  layer_set_update_proc(s_layer, update_proc);
  layer_add_child(parent, s_layer);
  s_callback = callback;
  stop();
}

void column_dial_destroy(void) {
  if (!s_layer) { return; }
  column_dial_enable(false);
  layer_destroy(s_layer);
  s_layer = NULL;
  s_callback = NULL;
}

void column_dial_enable(bool enable) {
  if (!s_layer || enable == s_enabled) { return; }
  s_enabled = enable;
  if (enable) {
    touch_service_subscribe(handle_touch, NULL);
  } else {
    touch_service_unsubscribe();
    stop();
  }
}

bool column_dial_in_progress(void) {
  return s_dial.active;
}

#endif // PBL_TOUCH
