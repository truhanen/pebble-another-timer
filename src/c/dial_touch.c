// SPDX-License-Identifier: GPL-3.0-only

#include "dial_touch.h"
#include "column_dial/column_dial.h"
#include "touch_dial/touch.h"

#if PBL_TOUCH

#define SWAP_RETRY_MS 200

static DialTouchSelectionCallback s_callback;
static Layer *s_parent;          // non-NULL while a dial exists
static bool s_enabled;
static bool s_want_columns;      // the configured style
static bool s_columns;           // the style of the dial that exists now
static AppTimer *s_swap_timer;

static void on_touch_selection(bool is_duration, uint8_t hours, uint8_t minutes, uint8_t seconds) {
  (void)is_duration;
  if (s_callback) { s_callback(hours, minutes, seconds); }
}

static void on_touch_event(const TouchEvent *event, void *context) {
  (void)event;
  (void)context;
}

static void swap_if_needed(void *context) {
  (void)context;
  s_swap_timer = NULL;
  if (!s_parent || s_columns == s_want_columns) { return; }
  if (dial_touch_in_progress()) {
    s_swap_timer = app_timer_register(SWAP_RETRY_MS, swap_if_needed, NULL);
    return;
  }
  Layer *parent = s_parent;
  DialTouchSelectionCallback callback = s_callback;
  bool enabled = s_enabled;
  dial_touch_destroy();
  dial_touch_create(parent, callback);
  if (enabled) { dial_touch_enable(true); }
}

void dial_touch_set_style(int style) {
  s_want_columns = style == DIAL_TOUCH_COLUMNS;
  if (!s_swap_timer) { swap_if_needed(NULL); }
}

void dial_touch_create(Layer *parent, DialTouchSelectionCallback callback) {
  s_parent = parent;
  s_callback = callback;
  s_columns = s_want_columns;
  if (s_columns) {
    column_dial_create(parent, callback);
  } else {
    touch_create(parent, on_touch_selection, on_touch_event);
  }
}

void dial_touch_destroy(void) {
  if (s_swap_timer) {
    app_timer_cancel(s_swap_timer);
    s_swap_timer = NULL;
  }
  if (s_columns) {
    column_dial_destroy();
  } else {
    touch_destroy();
  }
  s_parent = NULL;
  s_callback = NULL;
  s_enabled = false;
}

void dial_touch_enable(bool enable) {
  s_enabled = enable;
  if (s_columns) {
    column_dial_enable(enable);
  } else {
    touch_enable(enable);
  }
}

bool dial_touch_in_progress(void) {
  return s_columns ? column_dial_in_progress() : touch_in_progress();
}

#else

void dial_touch_set_style(int style) {
  (void)style;
}

void dial_touch_create(Layer *parent, DialTouchSelectionCallback callback) {
  (void)parent;
  (void)callback;
}

void dial_touch_destroy(void) {}

void dial_touch_enable(bool enable) {
  (void)enable;
}

bool dial_touch_in_progress(void) {
  return false;
}

#endif
