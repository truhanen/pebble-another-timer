// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 Tuomas Airaksinen
#include <pebble.h>
#include "timer_calc.h"
#include "timer_store.h"
#include "dial_touch.h"
#include "multitap_keyboard/multitap_keyboard/multitap_keyboard_window.h"
#include <string.h>

static Window *s_window;
static MenuLayer *s_menu;
static Layer    *s_empty_hint_layer;
static Layer    *s_main_bottom_bar_layer;
static int16_t   s_menu_selected_timer_idx = -1; // logical timer index selected in list (-1 => + New timer)
static bool      s_menu_internal_selection = false; // guards re-entrant selection callback during reselect
static int16_t   s_menu_visual_y = 0, s_menu_visual_h = 0;
static bool      s_menu_visual_valid = false;
static AppTimer *s_tick;

// Full-screen alarm shown when a timer reaches zero.
static Window *s_alarm_window;
static TextLayer *s_alarm_title;
static TextLayer *s_alarm_sub;
static Layer *s_alarm_lbl_up;    // "+1 Min" edge-rotated along the right edge, by the UP button
static Layer *s_alarm_lbl_down;  // "Stop" edge-rotated along the right edge, by the DOWN button
static Layer *s_alarm_lbl_back;  // "Keep running" edge-rotated along the left edge, by the BACK button
static TextLayer *s_alarm_elapsed;   // live "+MM:SS" overtime elapsed, below the title
static TextLayer *s_alarm_time;      // live current time, above the title
static int s_alarm_idx = -1;                 // config index the alarm screen is for
static char s_alarm_title_buf[NAME_LEN + 1]; // big name (or time if unnamed)
static char s_alarm_sub_buf[48];
static char s_alarm_elapsed_buf[24];
static char s_alarm_clock_buf[8];
// True when s_alarm_title_buf holds the tc_format_remaining time fallback
// (unnamed timer) rather than a user-entered name -- the fallback is never
// word-wrapped (see alarm_title_font), since wrapping would hyphen-split a
// short MM:SS value mid-digit.
static bool s_alarm_title_is_time = false;
// True while the current alarm-dismissal chain started from a launch where
// nothing of this app's was on screen before it (a wakeup-triggered launch -
// see init()). Consulted once the alarm queue drains, then reset; a later,
// genuinely-in-session expiry always finds this false.
static bool s_alarm_from_wakeup_launch = false;

// Repeating "alarm clock" buzz: re-fire alarm_vibrate() on a timer until the
// user dismisses, capped at ALARM_BUZZ_MAX_S so an unattended watch stops
// buzzing (stock Pebble alarm caps at 10 min; see PebbleOS alarm_popup.c).
#define ALARM_BUZZ_INTERVAL_MS 4000   // ~pattern length (2.8s) + a short gap
#define ALARM_BUZZ_MAX_S       600    // 10 min, then stop buzzing (screen stays)
static AppTimer *s_alarm_buzz_timer;
static int64_t   s_alarm_buzz_start_s;

static Timer s_timers[MAX_TIMERS];
static bool s_delete_on_finish[MAX_TIMERS];  // true => timer is deleted (not kept) once it finishes/stops; never phone-synced while true
static bool s_vibration_enabled[MAX_TIMERS]; // per-timer alarm vibration on/off; never phone-synced
static bool s_sound_enabled[MAX_TIMERS];     // per-timer alarm sound on/off; never phone-synced
static int8_t s_unnamed_star[MAX_TIMERS]; // unnamed timers: per-duration creation-order rank for stable sorting
static int s_count = 0;
static int s_order[MAX_TIMERS];   // display order, rebuilt on reload per s_sort
static SortMode s_sort = SORT_MRU;
static bool s_auto_return_start = true; // config: pop to watchface after a start/resume
static bool s_auto_return_stop = true; // config: pop to watchface after stopping a timer
static bool s_running_first = true; // config: group RUNNING first, then PAUSED
static bool s_default_finish_delete = true; // config: "Default action after timer finishes" default for new timers
static bool s_launch_sync = false; // config: subtract elapsed-from-launch on starts
static int s_vibe_pattern = 0; // config: alarm vibration pattern - 0=Double, 1=Short, 2=Long
static int s_audio_volume = 0; // config: alarm beep volume, 0-100 (0 = sound disabled globally)
static bool s_default_vibration_enabled = true; // config: default "Vibration" for newly created timers
static bool s_default_sound_enabled = true; // config: default "Sound" for newly created timers
static bool s_run_on_create = true; // config: start a newly created timer immediately
static bool s_keyboard_on_new_timer = true; // config: show label keyboard after "+ New timer" dial confirm
static bool s_keyboard_on_main_touch = false; // config: show label keyboard after main-view touch dial
static uint16_t s_app_launch_ms = 0; // millisecond part of s_app_launch_s
static int64_t s_app_launch_s = 0; // app launch timestamp for launch-sync elapsed
static uint16_t s_next_local_id = 1; // counter for watch-assigned Timer.id (see next_watch_timer_id)

// Assign a fresh, persistent id for a timer created on-watch. High bit set keeps
// this disjoint from phone-assigned ids (see genTimerId in timer_config.ts, which
// only ever produces ids with the high bit clear).
static uint32_t next_watch_timer_id(void) {
  uint32_t id = 0x80000000u | s_next_local_id;
  s_next_local_id++;
  store_save_next_local_id(s_next_local_id);
  return id;
}

// ---- per-timer detail window: long-press menu workflow ----
static Window *s_detail_window;
static MenuLayer *s_detail_menu;
static Layer *s_detail_bottom_bar_layer;
static int16_t s_detail_idx = -1;   // config index the detail window is showing
static DetailAction s_detail_acts[7];
static int8_t s_detail_act_count = 0;
static int16_t s_new_timer_idx = -1;  // index in s_timers of an un-started draft new timer, or -1
static int32_t s_detail_edit_secs = 60;
typedef enum { DSTYLE_LEGACY = 0, DSTYLE_LONG_EXISTING = 1, DSTYLE_LONG_NEW = 2 } DetailStyle;
static DetailStyle s_detail_style = DSTYLE_LEGACY;
static int16_t s_label_target_idx = -1; // timer index receiving keyboard-entered label
static DetailStyle s_label_return_style = DSTYLE_LONG_NEW; // detail style to restore after label input
static bool s_detail_advancing = false; // true while pushing a modal from detail window
static bool s_new_flow_open_label_after_dial = false; // chain new timer: dial -> label -> menu
static AppTimer *s_new_flow_label_timer = NULL;
static AppTimer *s_dial_touch_confirm_timer = NULL;
static AppTimer *s_main_touch_confirm_timer = NULL;
static int32_t s_main_touch_secs = 0;
static int16_t s_new_flow_label_idx = -1;
static bool s_dial_existing_duration_edit = false; // true while editing existing timer duration from edit menu

// ---- time edit dial window (opened before long-press/new confirmation menu) ----
static Window *s_dial_window;
static Layer *s_dial_layer;
static int8_t s_dial_field = 1; // 0=hour, 1=minute, 2=second
static bool s_dial_advancing = false; // true while transitioning dial -> confirmation
static AppTimer *s_dial_hold_timer;
static int8_t s_dial_hold_delta; // +1 (UP) or -1 (DOWN)
static uint16_t s_dial_hold_steps;
static uint32_t s_dial_hold_next_due_ms;
#define DIAL_HMS_FIRST_REPEAT_MS 200
#define DIAL_HOLD_POLL_MS 20
#define DIAL_TRI_HW 10
#define DIAL_TRI_H 12

// ---- transient "Started" confirmation shown ~1.1s before auto-return closes the app ----
static Window  *s_confirm_window;
static Layer   *s_confirm_layer;
static AppTimer *s_confirm_timer;
static char s_confirm_name[NAME_LEN + 1];
static char s_confirm_time[16];
static bool s_confirm_named;

// ---- delete-confirm menu: Delete/Cancel rows ----
static Window   *s_del_window;
static MenuLayer *s_del_menu;
// DELCONF_ACTION: a direct delete action (dial long-press) -> Delete row
// deletes now, Cancel exits the whole edit flow back to the list.
// DELCONF_TOGGLE_STOPPED: the After-finished toggle was just flipped
// Save -> Delete on an already-stopped timer -> Delete row deletes now (no
// future finish/stop transition left to apply it), Cancel reverts the toggle.
// DELCONF_TOGGLE_RUNNING: same flip on a still-running timer -> "Delete after
// finished" row just leaves the flag set (deletion is deferred to that
// timer's natural finish/stop), Cancel reverts the toggle.
typedef enum { DELCONF_ACTION, DELCONF_TOGGLE_STOPPED, DELCONF_TOGGLE_RUNNING } DelConfirmKind;
static DelConfirmKind s_del_confirm_kind;

static int64_t now_s(void) { return (int64_t)time(NULL); }

// Same clock as now_s(), plus its millisecond part (for overtime hundredths).
static int64_t now_s_ms(uint16_t *ms) {
  time_t s;
  time_ms(&s, ms);
  return (int64_t)s;
}

#ifdef APP_TEST_HOOKS
// Test-only: explicit, per-value display overrides (main list rows/detail
// header/alarm overtime counter, the bottom bar + alarm screen clock, and
// the bottom bar's elapsed-since-launch). Each independently records
// whether the requested value was within tolerance of the app's own real
// ground truth at the moment it was set (see inbox_received()) - a
// screenshot taken while an override is "invalid" gets that one reading
// visibly marked wrong instead of silently showing a stale/wrong number.
// None of this ever touches any timer's real end_time/state or anything
// else that reads now_s() for LOGIC (sweep_expiries(), rearm_wakeup(),
// sort order, persistence, ...) - only what gets painted.
static bool    s_test_remaining_override_set[MAX_TIMERS];
static int32_t s_test_remaining_override_secs[MAX_TIMERS];
static bool    s_test_remaining_override_invalid[MAX_TIMERS];

static bool s_test_clock_override_set = false;
static char s_test_clock_override_str[6];  // "HH:MM\0"
static bool s_test_clock_override_invalid = false;

static bool    s_test_launch_elapsed_override_set = false;
static int32_t s_test_launch_elapsed_override_secs = 0;
static bool    s_test_launch_elapsed_override_invalid = false;
#endif

// What ml_draw_detail_line()/ml_draw_row()/the
// other timer-specific display sites use as "now" for a given timer's
// remaining/overtime computation - the real clock, unless that timer has
// an active TestSetTimerRemainingDisplay override (see inbox_received()),
// in which case "now" is derived backwards from the override
// (end_time - override) so every existing tc_remaining_now()/
// ml_row_colors() formula stays untouched; only the "now" fed into it
// changes. Every LOGIC now_s() call site (expiry, wakeup, persistence,
// sort order, ...) is untouched by this.
static int64_t effective_now_for(int idx, const Timer *t) {
#ifdef APP_TEST_HOOKS
  if (idx >= 0 && idx < MAX_TIMERS && s_test_remaining_override_set[idx]) {
    return t->end_time - s_test_remaining_override_secs[idx];
  }
#endif
  return now_s();
}

// True if `idx`'s display override was set with a tolerance and the
// requested value didn't actually match real ground truth at set-time -
// callers swap in a visible marker instead of the (still frozen) value.
static bool remaining_override_invalid(int idx) {
#ifdef APP_TEST_HOOKS
  return idx >= 0 && idx < MAX_TIMERS
      && s_test_remaining_override_set[idx] && s_test_remaining_override_invalid[idx];
#else
  return false;
#endif
}

// Direct override-value substitution for TEXT formatting call sites that
// show a timer's remaining/duration - unlike effective_now_for() (which
// only affects RUNNING timers, since tc_remaining_now() ignores its `now`
// argument entirely for TS_PAUSED/TS_IDLE, returning t->remaining/
// t->duration verbatim), this lets an override reach a paused/idle
// timer's shown value too, by bypassing tc_remaining_now() rather than
// trying to influence its input. Mathematically identical to the
// effective_now_for() result for a RUNNING timer (tc_remaining_now(t,
// t->end_time - override) == override), so callers can use this
// unconditionally instead of re-deriving via effective_now_for() purely
// for text - effective_now_for() itself remains the right tool wherever
// a caller specifically needs a "now" value (color/overtime-state
// determination via ml_row_colors()/tc_is_overtime(), which - unlike the
// text - IS state-dependent even for the "now" it's given).
static bool remaining_override_get(int idx, int32_t *out) {
#ifdef APP_TEST_HOOKS
  if (idx >= 0 && idx < MAX_TIMERS && s_test_remaining_override_set[idx]) {
    *out = s_test_remaining_override_secs[idx];
    return true;
  }
  return false;
#else
  (void)out;
  return false;
#endif
}

// Clock display override: draw_bottom_bar()/refresh_alarm_clock_text()
// fall through to the real clock when this returns false.
static bool test_clock_override_get(char *buf, size_t n) {
#ifdef APP_TEST_HOOKS
  if (s_test_clock_override_set) {
    snprintf(buf, n, "%s", s_test_clock_override_str);
    return true;
  }
  return false;
#else
  (void)buf; (void)n;
  return false;
#endif
}

static bool test_clock_override_invalid(void) {
#ifdef APP_TEST_HOOKS
  return s_test_clock_override_set && s_test_clock_override_invalid;
#else
  return false;
#endif
}

// Launch-elapsed display override: draw_bottom_bar() falls through to the
// real raw_launch_elapsed_s() when this returns false.
static bool test_launch_elapsed_override_get(int32_t *out) {
#ifdef APP_TEST_HOOKS
  if (s_test_launch_elapsed_override_set) { *out = s_test_launch_elapsed_override_secs; return true; }
  return false;
#else
  (void)out;
  return false;
#endif
}

static bool test_launch_elapsed_override_invalid(void) {
#ifdef APP_TEST_HOOKS
  return s_test_launch_elapsed_override_set && s_test_launch_elapsed_override_invalid;
#else
  return false;
#endif
}

// Seconds since app launch, regardless of the launch-sync config toggle — used
// for the bottom bar's always-on elapsed display and (via launch_elapsed_s()) for
// real launch-sync start-time adjustment - the display override above deliberately
// wraps this rather than living inside it, so a display-only override can never
// leak into that real logic.
static int32_t raw_launch_elapsed_s(void) {
  if (s_app_launch_s <= 0) { return 0; }
  int64_t d = now_s() - s_app_launch_s;
  if (d < 0) { d = 0; }
  if (d > INT32_MAX) { d = INT32_MAX; }
  return (int32_t)d;
}

static int32_t launch_elapsed_s(void) {
  if (!s_launch_sync) { return 0; }
  return raw_launch_elapsed_s();
}

static int32_t launch_adjust_start_secs(int32_t base) {
  // May be <= 0 if launch-elapsed time exceeds `base` - that's fine, it
  // starts the timer already in overtime (end_time in the past), and the
  // caller's finish_start_tail() sweep fires the alarm right away instead of
  // artificially delaying it by flooring to a fake 1s countdown.
  return base - launch_elapsed_s();
}

static bool launch_sync_applies_for_timer(const Timer *t) {
  if (!s_launch_sync || s_app_launch_s <= 0) { return false; }
  if (!t) { return true; }
  if (t->state == TS_PAUSED) { return false; }
  return true;
}

static int32_t launch_adjust_start_secs_for_timer(const Timer *t, int32_t base) {
  if (!launch_sync_applies_for_timer(t)) {
    // A PAUSED resume passes `base` through untouched, even if negative -
    // that's an overtime offset being preserved, not an unset/zero value to
    // floor. Every other case (launch sync globally off, no timer) is a
    // fresh start, so floor it at 1s.
    // A stopwatch (0-length timer) starts from exactly 0.
    bool is_paused_resume = t && t->state == TS_PAUSED;
    bool is_stopwatch = t && tc_is_stopwatch(t);
    if (!is_paused_resume && !is_stopwatch && base < 1) { base = 1; }
    return base;
  }
  return launch_adjust_start_secs(base);
}

#define BOTTOM_BAR_H 28

static int16_t bottom_bar_top_for_bounds(GRect bounds) {
  return bounds.size.h - BOTTOM_BAR_H + 3;
}

static GRect bottom_bar_rect_for_bounds(GRect bounds) {
  return GRect(0, bottom_bar_top_for_bounds(bounds), bounds.size.w, BOTTOM_BAR_H);
}

static GFont bottom_bar_font_for_width(int16_t width) {
  return fonts_get_system_font((width <= 144) ? FONT_KEY_GOTHIC_18_BOLD : FONT_KEY_GOTHIC_24_BOLD);
}

static int16_t bottom_bar_text_h_for_width(int16_t width) {
  return (width <= 144) ? 22 : 28;
}

static bool detail_style_has_bottom_bar(void) {
  return true;
}

static bool battery_saver_active(void);   // defined below, with the idle/input tracking

// "00:12:34" -> "00:12:--", "-12:34.56" -> "-12:--.--"
static void mask_seconds(char *buf) {
  char *p = strrchr(buf, ':');
  for (; p && *p; p++) {
    if (*p >= '0' && *p <= '9') { *p = '-'; }
  }
}

static void draw_bottom_bar(GContext *gctx, GRect bounds) {
  graphics_context_set_stroke_color(gctx, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
  graphics_context_set_stroke_width(gctx, 1);
  graphics_draw_line(gctx,
    GPoint(bounds.origin.x, bounds.origin.y),
    GPoint(bounds.origin.x + bounds.size.w - 1, bounds.origin.y));
  graphics_context_set_fill_color(gctx, GColorBlack);
  graphics_fill_rect(gctx, GRect(bounds.origin.x, bounds.origin.y + 1, bounds.size.w, bounds.size.h - 1),
    0, GCornerNone);

  char left[16];
  if (!test_clock_override_get(left, sizeof(left))) { clock_copy_time_string(left, sizeof(left)); }
  else if (test_clock_override_invalid()) { snprintf(left, sizeof(left), "BAD"); }
  char elapsed[16];
  int32_t elapsed_secs;
  if (!test_launch_elapsed_override_get(&elapsed_secs)) { elapsed_secs = raw_launch_elapsed_s(); }
  if (test_launch_elapsed_override_invalid()) { snprintf(elapsed, sizeof(elapsed), "BAD"); }
  else { tc_format_remaining(elapsed, sizeof(elapsed), elapsed_secs); }
  if (battery_saver_active()) { mask_seconds(elapsed); }
  char right[24];
  snprintf(right, sizeof(right), "%s", elapsed);

  const GFont f = bottom_bar_font_for_width(bounds.size.w);
  const int th = bottom_bar_text_h_for_width(bounds.size.w);
  const int ty = bounds.origin.y + (bounds.size.h - th) / 2 - 4;
  graphics_context_set_text_color(gctx, GColorWhite);
  graphics_draw_text(gctx, left, f, GRect(bounds.origin.x + 4, ty, bounds.size.w - 8, th),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_draw_text(gctx, right, f, GRect(bounds.origin.x + 4, ty, bounds.size.w - 8, th),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
}

static void format_launch_sync_suffix(char *buf, size_t n) {
  int32_t e = launch_elapsed_s();
  int m = e / 60;
  int s = e % 60;
  snprintf(buf, n, "-%d:%02d", m, s);
  if (battery_saver_active()) { mask_seconds(buf); }
}

// Close the app to the WATCHFACE (not the launcher). exit_reason_set tells
// PebbleOS this was a completed action, so it returns to the watchface; without
// it window_stack_pop_all lands back wherever the app was launched from.
static void close_to_watchface(void) {
  exit_reason_set(APP_EXIT_ACTION_PERFORMED_SUCCESSFULLY);
  window_stack_pop_all(true);
}

// A per-timer window only goes stale if it's showing the SAME timer the
// alarm action just modified/deleted; a window for a different timer (e.g.
// the user was editing timer A's duration when unrelated timer B fired)
// carries no risk and is left in place so dismissing the alarm reveals it
// unchanged - see close_stale_timer_menus's callers for why.
static void close_stale_timer_menus(int timer_idx) {
  if (s_detail_idx != timer_idx) { return; }
  if (s_del_window && window_stack_contains_window(s_del_window)) {
    window_stack_remove(s_del_window, false);
  }
  if (s_dial_window && window_stack_contains_window(s_dial_window)) {
    window_stack_remove(s_dial_window, false);
  }
  if (s_detail_window && window_stack_contains_window(s_detail_window)) {
    window_stack_remove(s_detail_window, false);
  }
}

// ---- idle auto-exit: return to the watchface after s_idle_timeout_sec of no
// button press in the list/detail views. Armed in each target window's .appear,
// cancelled in .disappear (so the alarm / confirm / delete modals pause it for
// free), and reset by every action handler. 0 = feature off. ----
static int       s_idle_timeout_sec; // seconds; 0 disables
static AppTimer *s_idle_timer;
static bool      s_config_open = false; // true while the phone config page is open (pauses idle)
static bool      s_overtime_stay_open = true; // config: no idle auto-exit while a timer is in overtime

static bool any_timer_in_overtime(void) {
  int64_t now = now_s();
  for (int i = 0; i < s_count; i++) {
    if (tc_is_overtime(&s_timers[i], now)) { return true; }
  }
  return false;
}

// ---- overtime hundredths: fast redraw of the list and the run control menu ----
// Runs only while one of them is on top and shows a timer under 1 h in overtime,
// and for OVERTIME_CS_*_ACTIVE_S after the last button press or touch; after that
// the normal 1 s tick shows "--" for the hundredths, to save battery.
#define OVERTIME_CS_LIST_ACTIVE_S 30
#define OVERTIME_CS_MENU_ACTIVE_S 60
#define OVERTIME_CS_MAX_S 3600
#define OVERTIME_CS_REDRAW_MS 70
static int64_t   s_last_input_s;
static AppTimer *s_overtime_cs_timer;

// ---- battery saver ----
// After s_battery_saver_sec without a button press or touch, ticking seconds are
// shown as "--" and tick_cb sleeps until the next minute change or expiry (see
// next_tick_ms()) instead of redrawing every second. Never while the alarm is up.
static int32_t   s_battery_saver_sec = 30;   // config; 0 = off

static bool battery_saver_active(void) {
  return s_battery_saver_sec > 0 && now_s() - s_last_input_s >= s_battery_saver_sec
      && window_stack_get_top_window() != s_alarm_window;
}

// Whether the battery saver hides this timer's seconds. Not in a countdown's final minute.
static bool timer_seconds_hidden(const Timer *t) {
  return t->state == TS_RUNNING && battery_saver_active() && !tc_in_final_minute(t, now_s());
}

// Tick right away, e.g. to leave the battery saver or pick up changed timers.
static void tick_soon(void) {
  if (s_tick) { app_timer_reschedule(s_tick, 1); }
}

static bool overtime_cs_active(int active_s) {
  return now_s() - s_last_input_s < active_s && !battery_saver_active();
}

// Shown overtime of timer `idx` (running or paused, test overrides included) in ms;
// false if it is not in overtime.
static bool overtime_ms_shown(int idx, int64_t *out) {
  const Timer *t = &s_timers[idx];
  if (t->state == TS_IDLE) { return false; }
  int32_t secs;
  if (remaining_override_get(idx, &secs)) {
    if (secs > 0) { return false; }
    *out = -(int64_t)secs * 1000;
    return true;
  }
  uint16_t ms;
  int64_t now = now_s_ms(&ms);
  if (!tc_is_overtime(t, now) && !(t->state == TS_PAUSED && t->remaining <= 0)) { return false; }
  *out = tc_overtime_ms(t, now, ms);
  return true;
}

// Writes that overtime as "-MM:SS.cc", or "-MM:SS.--" once the hundredths have
// stopped running. False from 1 h on: the caller then uses its normal format.
static bool overtime_format_cs(char *buf, size_t n, int idx, int64_t overtime_ms, int active_s) {
  if (overtime_ms >= (int64_t)OVERTIME_CS_MAX_S * 1000) { return false; }
  tc_format_overtime_cs(buf, n, overtime_ms);
  if (s_timers[idx].state != TS_PAUSED && !overtime_cs_active(active_s)) {
    size_t len = strlen(buf);
    buf[len - 1] = buf[len - 2] = '-';
  }
  return true;
}

static bool overtime_cs_ticks(int idx, int64_t now) {
  return tc_is_overtime(&s_timers[idx], now) && now - s_timers[idx].end_time < OVERTIME_CS_MAX_S;
}

// The menu to redraw for running hundredths, or NULL when none is needed.
static MenuLayer *overtime_cs_menu(void) {
  if (dial_touch_in_progress()) { return NULL; }
  Window *top = window_stack_get_top_window();
  int64_t now = now_s();
  if (s_detail_menu && top == s_detail_window) {
    bool shown = overtime_cs_active(OVERTIME_CS_MENU_ACTIVE_S)
        && s_detail_style == DSTYLE_LEGACY && s_detail_idx >= 0 && s_detail_idx < s_count
        && overtime_cs_ticks(s_detail_idx, now);
    return shown ? s_detail_menu : NULL;
  }
  if (s_menu && top == s_window && overtime_cs_active(OVERTIME_CS_LIST_ACTIVE_S)) {
    for (int i = 0; i < s_count; i++) {
      if (overtime_cs_ticks(i, now)) { return s_menu; }
    }
  }
  return NULL;
}

static void overtime_cs_timer_cb(void *ctx) {
  s_overtime_cs_timer = NULL;
  MenuLayer *menu = overtime_cs_menu();
  if (!menu) { return; }
  layer_mark_dirty(menu_layer_get_layer(menu));
  s_overtime_cs_timer = app_timer_register(OVERTIME_CS_REDRAW_MS, overtime_cs_timer_cb, NULL);
}

static void overtime_cs_ensure(void) {
  if (s_overtime_cs_timer || !overtime_cs_menu()) { return; }
  s_overtime_cs_timer = app_timer_register(OVERTIME_CS_REDRAW_MS, overtime_cs_timer_cb, NULL);
}

static void note_user_input(void) {
  bool was_saving = battery_saver_active();
  s_last_input_s = now_s();
  if (was_saving) { tick_soon(); }
  overtime_cs_ensure();
}

static void idle_cancel(void) {
  if (s_idle_timer) { app_timer_cancel(s_idle_timer); s_idle_timer = NULL; }
}
static void idle_fire(void *ctx) {
  s_idle_timer = NULL;
  Window *top = window_stack_get_top_window();
  // Never auto-exit while the full-screen alarm is up: covered windows already
  // pause the idle timer via .disappear (and alarm_appear cancels it again on
  // the way in, belt-and-braces), but this guard makes it impossible for a
  // stray idle_fire() to quit the app out from under a still-buzzing alarm
  // regardless of how the timer ended up armed.
  if (top == s_alarm_window) { return; }
  // Re-arming (instead of cancelling) lets auto-exit resume by itself once the
  // touch ends or no timer is in overtime any more.
  bool overtime_hold = s_overtime_stay_open && any_timer_in_overtime();
  if (overtime_hold || ((top == s_dial_window || top == s_window) && dial_touch_in_progress())) {
    if (!s_config_open && s_idle_timeout_sec > 0) {
      s_idle_timer = app_timer_register(s_idle_timeout_sec * 1000, idle_fire, NULL);
    }
    return;
  }
  close_to_watchface();
}
static void idle_reset(void) {
  note_user_input();
  if (s_config_open) return;           // never (re)arm while the phone config page is open
  if (s_idle_timeout_sec <= 0) { idle_cancel(); return; }
  if (s_idle_timer) { app_timer_reschedule(s_idle_timer, s_idle_timeout_sec * 1000); }
  else { s_idle_timer = app_timer_register(s_idle_timeout_sec * 1000, idle_fire, NULL); }
}
// Read the timeout seconds tolerantly: Clay's default auto-send delivers a
// `select` value as a CString; a custom handler sends an int. Returns -1 when
// the key is absent (leave the current value unchanged). NB: hand-rolled digit
// parse — atoi/strtol are NOT exported by the Core firmware (hard fault).
static int idle_read_seconds(Tuple *t) {
  if (!t) { return -1; }
  if (t->type == TUPLE_CSTRING) {
    int v = 0; const char *p = t->value->cstring;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); }
    return v;
  }
  return (int)t->value->int32;
}
static void idle_appear(Window *w) { idle_reset(); }
static void idle_disappear(Window *w) { idle_cancel(); }

// ---- wakeup: keep exactly ONE armed for the soonest running end_time ----
#ifdef APP_TEST_HOOKS
// Parses "HH:MM" into out_h/out_m (defaulting either to 0 on malformed
// input) - avoids sscanf(), which pulls in newlib's locale-aware scanf
// machinery and collides with Pebble SDK's own libpebble setlocale stub
// (duplicate-symbol link failure).
static void test_parse_hhmm(const char *s, int *out_h, int *out_m) {
  int h = 0, m = 0;
  const char *p = s ? s : "";
  while (*p >= '0' && *p <= '9') { h = h * 10 + (*p - '0'); p++; }
  if (*p == ':') { p++; }
  while (*p >= '0' && *p <= '9') { m = m * 10 + (*p - '0'); p++; }
  *out_h = h;
  *out_m = m;
}
#endif

// Arm the NEW wakeup BEFORE giving up the old one, so a transiently-refused
// schedule (slot taken / E_RANGE) can never leave the app with no wakeup at all.
// (The previous order cancelled first, so if every schedule attempt failed the
// app was left wakeup-less and the timer then expired silently while closed - no
// buzz, just a red 00:00:00 on the next open.)
//
// Deliberately exact-time-or-nothing: this never nudges forward to some
// other, later time on its own. On failure the timer simply has no wakeup
// until the next natural state change (which happens often - nearly every
// button press calls this) retries the exact time again. A failure (out of
// wakeup slots) is only logged: only this app's own wakeups can collide with
// each other now, and the single wakeup armed here is replaced in step 2.
static void rearm_wakeup(void) {
  int32_t old = store_load_wakeup_id();
  int64_t soon;
  if (!tc_soonest_end(s_timers, s_count, now_s(), &soon)) {
    // No running timers with a future end_time (none running, or all sitting
    // in overtime): drop any armed wakeup.
    if (old >= 0) { wakeup_cancel(old); store_save_wakeup_id(-1); }
    return;
  }
  time_t nowt = time(NULL);
  time_t base = (time_t)soon;
  if (base <= nowt) { base = nowt + 1; }

  // 1) Try the exact desired time while KEEPING the old wakeup, so a success never
  //    leaves a gap with nothing armed. Fresh arms and changed-soonest re-arms take
  //    this path and land exactly on time.
  WakeupId id = wakeup_schedule(base, 0, true);
  if (id >= 0) {
    if (old >= 0 && old != id) { wakeup_cancel(old); }
    store_save_wakeup_id(id);
    return;
  }
  // 2) Exact slot refused. The usual reason is our OWN existing wakeup sitting
  //    within the 1-min guard (a redundant re-arm for an unchanged soonest), so
  //    drop it and retry the SAME exact time once - this isn't a nudge, just
  //    freeing our own stale reservation.
  if (old >= 0) { wakeup_cancel(old); store_save_wakeup_id(-1); }
  id = wakeup_schedule(base, 0, true);
  if (id >= 0) {
    store_save_wakeup_id(id);
    return;
  }
  APP_LOG(APP_LOG_LEVEL_WARNING, "wakeup_schedule failed");
}

static void persist_all(void) {
  uint32_t mask = 0, vibe_mask = 0, sound_mask = 0;
  for (int i = 0; i < s_count && i < 32; i++) {
    if (s_delete_on_finish[i]) { mask |= (1u << i); }
    if (s_vibration_enabled[i]) { vibe_mask |= (1u << i); }
    if (s_sound_enabled[i]) { sound_mask |= (1u << i); }
  }
  store_save(s_timers, s_count);
  store_save_delete_on_finish_mask(mask);
  store_save_vibration_mask(vibe_mask);
  store_save_sound_mask(sound_mask);
}

// Forward declarations used by reload_ui (implemented later in file).
static int ml_row_for_timer_primary(int timer_idx, int selected_idx);
static int ml_row_for_new(int selected_idx);
static bool ml_block_for_selection(int selected_idx, int *out_y, int *out_h);
static void ml_scroll_item_bounds_into_view(int item_y, int item_h);

static void rebuild_order(void) {
  tc_display_order(s_timers, s_count, s_sort, now_s(), s_order, s_running_first);
  // For unnamed timers with identical durations, keep creation order (fewer '*' first).
  for (int i = 1; i < s_count; i++) {
    int key = s_order[i];
    if (s_timers[key].name[0] != 0) { continue; }
    int key_d = s_timers[key].duration;
    int key_s = s_unnamed_star[key];
    if (key_s < 0) { continue; }
    int j = i - 1;
    while (j >= 0) {
      int cur = s_order[j];
      if (s_timers[cur].name[0] != 0) { break; }
      if (s_timers[cur].duration != key_d) { break; }
      int cur_s = s_unnamed_star[cur];
      if (cur_s < 0 || cur_s <= key_s) { break; }
      s_order[j + 1] = cur;
      j--;
    }
    s_order[j + 1] = key;
  }
}

// Reload the list without it counting as a user scroll: menu_layer_reload_data()
// calls .selection_changed by itself, and the 1 s tick reloads the list whenever a
// timer runs, so otherwise idle auto-exit would be postponed forever.
static void ml_reload_data(void) {
  bool was_internal = s_menu_internal_selection;
  s_menu_internal_selection = true;
  menu_layer_reload_data(s_menu);
  s_menu_internal_selection = was_internal;
}

static void reload_ui(void) {
  rebuild_order();
  if (s_menu_selected_timer_idx != -1) {
    int row = ml_row_for_timer_primary(s_menu_selected_timer_idx, s_menu_selected_timer_idx);
    if (row < 0) { s_menu_selected_timer_idx = (s_count > 0) ? (int16_t)s_order[0] : -1; }
  }
  if (s_menu) {
    ml_reload_data();
    int target_row = (s_menu_selected_timer_idx == -1)
      ? ml_row_for_new(s_menu_selected_timer_idx)
      : ml_row_for_timer_primary(s_menu_selected_timer_idx, s_menu_selected_timer_idx);
    if (target_row >= 0) {
      s_menu_internal_selection = true;
      menu_layer_set_selected_index(s_menu, (MenuIndex){ .section = 0, .row = (uint16_t)target_row }, MenuRowAlignNone, false);
      s_menu_internal_selection = false;
      int y = 0, h = 0;
      if (ml_block_for_selection(s_menu_selected_timer_idx, &y, &h)) {
        s_menu_visual_y = (int16_t)y;
        s_menu_visual_h = (int16_t)h;
        s_menu_visual_valid = true;
        ml_scroll_item_bounds_into_view(y, h);
      }
    }
  }
  if (s_empty_hint_layer) { layer_mark_dirty(s_empty_hint_layer); }
}

static int next_unnamed_star(int32_t duration) {
  int m = -1;
  for (int i = 0; i < s_count; i++) {
    if (s_timers[i].name[0] != 0) { continue; }
    if (s_timers[i].duration != duration) { continue; }
    if (s_unnamed_star[i] > m) { m = s_unnamed_star[i]; }
  }
  return m + 1;
}

static int next_unnamed_star_excluding(int32_t duration, int exclude_idx) {
  int m = -1;
  for (int i = 0; i < s_count; i++) {
    if (i == exclude_idx) { continue; }
    if (s_timers[i].name[0] != 0) { continue; }
    if (s_timers[i].duration != duration) { continue; }
    if (s_unnamed_star[i] > m) { m = s_unnamed_star[i]; }
  }
  return m + 1;
}

static void ensure_unnamed_star(int idx) {
  if (idx < 0 || idx >= s_count) { return; }
  Timer *t = &s_timers[idx];
  if (t->name[0] != 0) { return; }
  if (s_unnamed_star[idx] >= 0) { return; }
  s_unnamed_star[idx] = next_unnamed_star(t->duration);
}

static void assign_unnamed_star_for_duration(int idx, int32_t duration) {
  if (idx < 0 || idx >= s_count) { return; }
  if (s_timers[idx].name[0] != 0) { s_unnamed_star[idx] = -1; return; }
  s_unnamed_star[idx] = next_unnamed_star_excluding(duration, idx);
}

static void ensure_ticking(void);   // defined below; used by start/alarm handlers
static void open_detail_window(int timer_idx, DetailStyle style);  // defined below; used by alarm + menus
static void open_dial_window(int timer_idx, DetailStyle style);    // defined below; used by long/new flows
static void dial_touch_selected(uint8_t hours, uint8_t minutes, uint8_t seconds);
static void main_touch_selected(uint8_t hours, uint8_t minutes, uint8_t seconds);
static void open_delete_confirm(DelConfirmKind kind); // defined below; delete confirm modal
static void remove_timer_at(int idx); // defined below; used by alarm stop/delete paths
static int sweep_expiries(void); // defined below; used by tick/start helpers
static void trigger_alarm(int idx, int count); // defined below; alarm UI path
static bool show_next_pending_alarm(void); // defined below; alarm-queue chaining
static int ml_row_for_timer_primary(int timer_idx, int selected_idx); // defined below; list row mapping
static int ml_row_for_new(int selected_idx); // defined below; list row mapping for leading + New timer row
static bool ml_block_for_selection(int selected_idx, int *out_y, int *out_h); // defined below; highlight block
static bool ml_current_highlight_rect(int *out_y, int *out_h); // defined below; animated/static rect
static void ml_scroll_item_bounds_into_view(int item_y, int item_h); // defined below
static void apply_overwrite_only(int idx, int32_t secs, const char *name); // defined below

static void start_with_secs(Timer *t, int32_t secs) {
  uint16_t ms;
  int64_t now = now_s_ms(&ms);
  tc_extend(t, secs, now);  // secs may be <=0 (immediate expiry on next sweep/check)
  if (tc_is_stopwatch(t)) {
    // Count from the exact moment: this press, or the app launch when launch-synced.
    t->frac_ms = (s_launch_sync && t->end_time == s_app_launch_s) ? s_app_launch_ms : ms;
  }
}

// Whether starting timer `idx` closes back to the watchface. Never for a
// stopwatch: it is started to be watched.
static bool start_returns_to_watchface(int idx) {
  return s_auto_return_start && !tc_is_stopwatch(&s_timers[idx]);
}

typedef enum { START_FIRED, START_OK } StartTailResult;

static StartTailResult finish_start_tail(int idx) {
  int fired = sweep_expiries();
  persist_all();
  rearm_wakeup();
  ensure_ticking(); reload_ui();
  if (fired) { show_next_pending_alarm(); return START_FIRED; }
  return START_OK;
}

// Mark every newly-expired RUNNING timer alarm_pending (still RUNNING - now in
// overtime). Returns the count that NEWLY expired this sweep. No UI here.
static int sweep_expiries(void) {
  int fired = 0;
  int64_t now = now_s();
  for (int i = 0; i < s_count; i++) {
    if (tc_check_expiry(&s_timers[i], now)) { fired++; }
  }
  return fired;
}

// First timer still awaiting an alarm-screen acknowledgement, or -1.
static int first_pending_alarm_idx(void) {
  for (int i = 0; i < s_count; i++) {
    if (s_timers[i].alarm_pending) { return i; }
  }
  return -1;
}

static int pending_alarm_count(void) {
  int n = 0;
  for (int i = 0; i < s_count; i++) {
    if (s_timers[i].alarm_pending) { n++; }
  }
  return n;
}

// Show the alarm screen for the next timer still awaiting acknowledgement, if
// any (chains through every expired timer instead of just the first). Returns
// whether one was shown.
static bool show_next_pending_alarm(void) {
  int idx = first_pending_alarm_idx();
  if (idx < 0) { return false; }
  trigger_alarm(idx, pending_alarm_count());
  return true;
}

// ---- full-screen alarm when a timer finishes ----
// Vibration pattern selector, configured via s_vibe_pattern (0=Double, 1=Short, 2=Long).
static void alarm_vibrate(void) {
  switch (s_vibe_pattern) {
    case 1: vibes_short_pulse(); break;
    case 2: vibes_long_pulse(); break;
    default: vibes_double_pulse(); break;
  }
}

#if PBL_SPEAKER
// A short beep-silence-beep-silence sequence, played at `volume` (0-100).
// No-op when volume is 0 or the speaker is muted. A ~100ms silent note is
// always prepended before the real sequence -- a deliberate glitch
// workaround for an observed issue where the very first note of a
// speaker_play_notes() sequence sometimes doesn't play correctly.
static void alarm_play_audio(uint8_t volume) {
  static const SpeakerNote lead_in = {
    .midi_note = 0, .waveform = SpeakerWaveformSine, .duration_ms = 100, .velocity = 0, .reserved = 0
  };
  static const SpeakerNote beep = {
    .midi_note = 95, .waveform = SpeakerWaveformSquare, .duration_ms = 150, .velocity = 0, .reserved = 0
  };
  static const SpeakerNote silence = {
    .midi_note = 0, .waveform = SpeakerWaveformSine, .duration_ms = 100, .velocity = 0, .reserved = 0
  };
  static const SpeakerNote notes[5] = { lead_in, beep, silence, beep, silence };
  if (volume > 0 && !speaker_is_muted()) {
    speaker_play_notes(notes, ARRAY_LENGTH(notes), volume);
  }
}
#endif

// Re-buzz on a repeating timer until the 10-min cap; then stop scheduling but
// leave the alarm window up (the user must press Stop/+1 Min to dismiss).
static void alarm_buzz_cb(void *ctx) {
  s_alarm_buzz_timer = NULL;
  if (now_s() - s_alarm_buzz_start_s >= ALARM_BUZZ_MAX_S) { return; }
  if (s_alarm_idx >= 0 && s_alarm_idx < s_count) {
    if (s_vibration_enabled[s_alarm_idx]) { alarm_vibrate(); }
#if PBL_SPEAKER
    if (s_sound_enabled[s_alarm_idx]) { alarm_play_audio((uint8_t)s_audio_volume); }
#endif
  }
  s_alarm_buzz_timer = app_timer_register(ALARM_BUZZ_INTERVAL_MS, alarm_buzz_cb, NULL);
}

static void alarm_buzz_start(void) {
  if (s_alarm_buzz_timer) { app_timer_cancel(s_alarm_buzz_timer); s_alarm_buzz_timer = NULL; }
  s_alarm_buzz_start_s = now_s();
  alarm_buzz_cb(NULL);   // buzz now (gated on s_alarm_idx's own vibration/sound toggles), then repeat
}

static void alarm_buzz_stop(void) {
  if (s_alarm_buzz_timer) { app_timer_cancel(s_alarm_buzz_timer); s_alarm_buzz_timer = NULL; }
  vibes_cancel();
#if PBL_SPEAKER
  speaker_stop();
#endif
}

// Once the alarm queue (show_next_pending_alarm) is drained, all three alarm
// actions below resolve dismissal the same way: reveal whatever was already
// on screen before the alarm fired - unless nothing was (a wakeup-triggered
// launch, s_alarm_from_wakeup_launch), in which case there's nothing of
// ours to reveal and the only sound choice is the watchface. This is
// deliberately NOT gated on AutoReturnStart/Stop - those settings govern
// voluntary start/stop actions elsewhere, not dismissing a screen the user
// never asked to see.
static void alarm_dismiss_tail(void) {
  if (s_alarm_from_wakeup_launch) { close_to_watchface(); }
  else { window_stack_remove(s_alarm_window, true); }
  s_alarm_from_wakeup_launch = false;
}

static void alarm_stop(ClickRecognizerRef rec, void *ctx) {
  // Stop: reset (or delete) the finished timer directly from the alarm, then
  // chain to the next queued alarm if another timer also expired.
  close_stale_timer_menus(s_alarm_idx);
  if (s_alarm_idx >= 0 && s_alarm_idx < s_count) {
    if (s_delete_on_finish[s_alarm_idx]) { remove_timer_at(s_alarm_idx); }
    else { tc_reset(&s_timers[s_alarm_idx], now_s()); }
    persist_all();
    rearm_wakeup();
    reload_ui();
  }
  if (show_next_pending_alarm()) { return; }
  alarm_dismiss_tail();
}

static void alarm_add_minute(ClickRecognizerRef rec, void *ctx) {
  // Snooze: run the finished timer for 1 more minute, then land back on
  // whatever was showing before (or chain to another queued alarm).
  close_stale_timer_menus(s_alarm_idx);
  int idx = s_alarm_idx;
  if (idx >= 0 && idx < s_count) {
    tc_add(&s_timers[idx], 60, now_s());
    persist_all();
    rearm_wakeup();
    ensure_ticking(); reload_ui();
  }
  if (show_next_pending_alarm()) { return; }
  alarm_dismiss_tail();
}

static void alarm_run_overtime(ClickRecognizerRef rec, void *ctx) {
  // "Overtime": acknowledge this alarm without stopping the timer - it keeps
  // counting in the background (red/orange row, offered Stop/Start in its
  // detail menu) - then chain to the next queued alarm.
  close_stale_timer_menus(s_alarm_idx);
  if (s_alarm_idx >= 0 && s_alarm_idx < s_count) {
    s_timers[s_alarm_idx].alarm_pending = false;
    persist_all();
  }
  if (show_next_pending_alarm()) { return; }
  alarm_dismiss_tail();
}

static void alarm_click_config(void *ctx) {
  window_single_click_subscribe(BUTTON_ID_DOWN, alarm_stop);          // Stop: reset + dismiss
  window_single_click_subscribe(BUTTON_ID_UP, alarm_add_minute);      // +1 Min: snooze + dismiss
  window_single_click_subscribe(BUTTON_ID_BACK, alarm_run_overtime);  // Overtime: dismiss, keep counting
}

// Column reserved along each edge of the alarm screen for a vertical,
// edge-rotated button label (see draw_edge_rotated_label below).
// layout_alarm_title no longer uses this flat value for its own
// wrap-fallback width - it measures each real label via
// edge_rotated_label_font instead (that flat guess was reserving ~40px
// per edge when the real labels only ever need ~20-24px, needlessly
// shrinking the title - see that function's own comment). Still used by
// layout_alarm_clock's box_w below, which - per ALARM_CLOCK_FONT_KEY's own
// comment - never actually needs to clear either label column in the
// first place (a short H:MM/HH:MM string there never reaches this far),
// so a flat, approximate cap is fine to leave as-is there.
#define ALARM_EDGE_TOP_MARGIN 4
#define ALARM_EDGE_BOTTOM_MARGIN 8
#define ALARM_EDGE_SIDE_MARGIN 0
#define ALARM_EDGE_LABEL_W 40

// Pebble has no rotated-text primitive -- graphics_draw_text is horizontal
// only, and there's no public API to get a GContext for an arbitrary
// offscreen GBitmap to render text into first. The only rotation primitive
// is graphics_draw_rotated_bitmap, which rotates a bitmap. So: draw the
// text normally into a scratch area of the real framebuffer, capture that
// framebuffer as the "source" bitmap, rotate-blit it onto the real
// destination, then erase the scratch area -- all within this one
// LayerUpdateProc call, so nothing scratch-y is ever actually presented
// (Pebble only presents the buffer state at the end of the update pass).
// `screen` is the alarm window's full size; `max_len` bounds how long the
// text is allowed to grow (font-fit below, so it never reaches the title in
// the middle of the screen); `right_edge` selects which screen edge the
// text runs flush against (true: right, by UP/DOWN; false: left, by BACK --
// rotated the opposite direction so it still reads right-side-up next to
// that edge); `anchor_top` true packs the rotated text against the screen's
// top edge, false against its bottom edge; `y_offset` nudges the label
// further along that axis (positive = further down the screen), for
// per-label fine-tuning independent of the other label(s) sharing the same
// anchor.
// graphics_text_layout_get_content_size's reported height doesn't leave
// room for descenders - only draw_edge_rotated_label's own scratch/crop/
// erase boxes need this padding (to avoid clipping a glyph, since those
// are sized directly off that measurement); it's a DRAWING safety margin,
// not real claimed ink. edge_rotated_label_font below leaves it out of
// what it reports, and draw_edge_rotated_label adds it itself, locally,
// right where it's needed - rather than baking it into the shared
// measurement and making every OTHER caller (layout_alarm_title's margin
// reservation - how far the rotated label can actually be SEEN to reach)
// subtract it back out again. Measured 2026-10-02 via APP_LOG
// instrumentation that this padding, when it WAS baked into the shared
// value, was costing "10:00:00" the last few px it needed to render at a
// noticeably larger font without truncating.
#define EDGE_LABEL_DESCENDER_PAD 6

// Picks the largest font (same ladder draw_edge_rotated_label itself draws
// with) whose pre-rotation width fits max_len, and reports its measured
// size, UNPADDED (see EDGE_LABEL_DESCENDER_PAD's own comment on why) -
// *out.h is what that label will actually be SEEN to reach along the
// screen edge once rotated (pre-rotation height becomes post-rotation
// width - see draw_edge_rotated_label's own comment on this axis swap).
// Factored out so layout_alarm_title/layout_alarm_clock can reserve
// exactly what a given label really needs instead of a flat, independently
// maintained guess (ALARM_EDGE_LABEL_W used to be exactly that: measured
// 2026-10-02 to be reserving ~40px per edge when the real labels only ever
// use ~20-24px, needlessly starving the title's own available width).
static GFont edge_rotated_label_font(const char *text, int max_len, GSize *out) {
  static const char *const keys[] = {
    FONT_KEY_GOTHIC_28_BOLD, FONT_KEY_GOTHIC_24_BOLD, FONT_KEY_GOTHIC_18_BOLD,
  };
  const GRect probe = GRect(0, 0, 2000, 40);
  GFont font = NULL;
  GSize sz;
  for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
    font = fonts_get_system_font(keys[i]);
    sz = graphics_text_layout_get_content_size(
        text, font, probe, GTextOverflowModeFill, GTextAlignmentLeft);
    if (sz.w <= max_len) { break; }
  }
  *out = sz;
  return font;
}

static void draw_edge_rotated_label(GContext *ctx, const char *text, GSize screen,
    int max_len, bool right_edge, bool anchor_top, int y_offset) {
  GSize sz;
  GFont font = edge_rotated_label_font(text, max_len, &sz);
  sz.h += EDGE_LABEL_DESCENDER_PAD;   // scratch/crop/erase need it; layout doesn't

  // Scratch: drawn flush-left, well below the title's own band (layout_
  // alarm_title caps the title layer's own frame bottom well above this),
  // sized exactly to the measured text so nothing beyond it is touched.
  const int scratch_y = screen.h * 78 / 100 - 18 + 27;
  const GRect scratch = GRect(4, scratch_y, sz.w, sz.h);
  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, text, font, scratch, GTextOverflowModeFill,
      GTextAlignmentLeft, NULL);

  // graphics_draw_rotated_bitmap rotates and draws its ENTIRE source bitmap
  // (anchored via src_ic/dest_ic, not cropped to some sub-rect around them)
  // -- so copy just the scratch rect's pixels into their own small bitmap
  // first, and rotate THAT, rather than passing the captured framebuffer
  // directly (which would rotate a copy of the whole screen on top of
  // itself, ghosting any other label/title already drawn elsewhere).
  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (fb) {
    GBitmap *crop = gbitmap_create_blank(GSize(sz.w, sz.h), GBitmapFormat8Bit);
    if (crop) {
      for (int y = 0; y < sz.h; y++) {
        GBitmapDataRowInfo src_row = gbitmap_get_data_row_info(fb, scratch.origin.y + y);
        GBitmapDataRowInfo dst_row = gbitmap_get_data_row_info(crop, y);
        memcpy(dst_row.data, src_row.data + scratch.origin.x, sz.w);
      }
    }
    graphics_release_frame_buffer(ctx, fb);

    if (crop) {
      const GPoint src_ic = GPoint(sz.w / 2, sz.h / 2);
      // sz.h is the text's rotated *width* and sz.w its rotated *height*
      // (rotating swaps the axes) -- position both edges with the fixed
      // margins above rather than centering in some larger reserved area.
      const int dest_x = right_edge
          ? screen.w - ALARM_EDGE_SIDE_MARGIN - sz.h / 2
          : ALARM_EDGE_SIDE_MARGIN + sz.h / 2;
      const int dest_y = (anchor_top
          ? ALARM_EDGE_TOP_MARGIN + sz.w / 2
          : screen.h - ALARM_EDGE_BOTTOM_MARGIN - sz.w / 2) + y_offset;
      const int32_t angle = right_edge ? DEG_TO_TRIGANGLE(270) : DEG_TO_TRIGANGLE(90);
      graphics_draw_rotated_bitmap(ctx, crop, src_ic, angle, GPoint(dest_x, dest_y));
      gbitmap_destroy(crop);
    }
  }

  // Erase the scratch text -- padded well beyond the measured content box
  // (glyph descenders/anti-aliasing can spill a few px past the measured
  // size), and never touching anything else since this corner is otherwise
  // unused.
  graphics_context_set_fill_color(ctx, GColorRed);
  graphics_fill_rect(ctx, GRect(scratch.origin.x - 4, scratch.origin.y - 4,
      scratch.size.w + 8, scratch.size.h + 12), 0, GCornerNone);
}

static void alarm_lbl_up_update_proc(Layer *l, GContext *ctx) {
  GRect b = layer_get_bounds(l);
  draw_edge_rotated_label(ctx, "+1 min", b.size, b.size.h / 2 - 6, true, true, 2);
}

static void alarm_lbl_down_update_proc(Layer *l, GContext *ctx) {
  GRect b = layer_get_bounds(l);
  draw_edge_rotated_label(ctx, "Stop", b.size, b.size.h / 2 - 6, true, false, -13);
}

static void alarm_lbl_back_update_proc(Layer *l, GContext *ctx) {
  GRect b = layer_get_bounds(l);
  draw_edge_rotated_label(ctx, "Keep running", b.size, b.size.h / 2 - 6, false, true, 0);
}

// The current time is shown at the bottom-left of the alarm screen, in the
// largest Gothic system font Pebble has (GOTHIC_28_BOLD -- there's no
// larger Gothic weight/size available). Left-aligned rather than centered:
// that corner is otherwise unused -- "Keep running" only reaches the TOP of
// the left edge column, and "Stop" only the BOTTOM of the RIGHT column
// (see draw_edge_rotated_label) -- so a short "H:MM"/"HH:MM" string
// anchored there never needs to clear either edge-label column the way the
// title does.
#define ALARM_CLOCK_FONT_KEY FONT_KEY_GOTHIC_28_BOLD

// Gap between the clock's own text and the screen's left/bottom edges --
// same values as the sibling pebble-another-alarm app's own bottom-left
// clock (its ALARM_CLOCK_LEFT_MARGIN/ALARM_CLOCK_BOTTOM_MARGIN).
#define ALARM_CLOCK_LEFT_MARGIN 5
#define ALARM_CLOCK_BOTTOM_MARGIN 2

// layout_alarm_title centres the title+elapsed block by FRAME geometry, but
// BITHAM_42_BOLD (the common case: a single-line title) and GOTHIC_24_BOLD
// (the elapsed row's fixed font) each carry their own invisible headroom
// above their visible ink -- a TextLayer positions text using the font's
// own ascent/line-height metrics, so a chunk of any frame's own y-origin is
// silently swallowed by this before a single visible pixel gets drawn --
// and that headroom is bigger than the corresponding blank space below the
// ink at the bottom of each layer's frame. Left uncorrected, a frame-centred
// block's VISIBLE ink ends up sitting measurably lower than centre (measured
// on-device via screenshot pixel-scanning: a single-line "0:06" title +
// "+MM:SS" elapsed row left a 79px gap above the visible digits and only a
// 64px gap below them, for an identical zone). This shifts the whole
// centred block up by half that measured 15px discrepancy to compensate.
// It's a single constant rather than a per-font table across the full
// alarm_title_font ladder (each smaller fallback font has its own, smaller
// rise/slack, not separately measured here) -- good enough to bring the
// common single-line case to a near-exact visual centre, with a small
// (imperceptible in practice) residual for the rarer shrunk-font cases.
#define ALARM_TITLE_BLOCK_VISUAL_SHIFT (-8)

// Largest-to-smallest title font ladder. layout_alarm_title first tries to
// fit the (possibly multi-row, word-wrapped) title at the largest font by
// growing into however much of the alarm-content zone is available once the
// elapsed-overtime row is placed dynamically right below it (see
// layout_alarm_title) -- font size only shrinks a step once even that whole
// zone isn't enough for the largest font's wrapped text, not merely because
// the text needs more than one line.
static const char *const ALARM_TITLE_FONT_KEYS[] = {
  FONT_KEY_BITHAM_42_BOLD,
  FONT_KEY_BITHAM_30_BLACK,
  FONT_KEY_GOTHIC_28_BOLD,
  FONT_KEY_GOTHIC_24_BOLD,
  FONT_KEY_GOTHIC_18_BOLD,
};

// Picks the largest font in the ladder whose word-wrapped layout (at box_w)
// fits within max_h, falling back to the smallest font if even that
// overflows (still better than the fixed largest font clipping outright).
// Default is centered, full width (box_w == full_w passed in by the
// caller); only when the text is too wide for that does the caller instead
// pass the narrower box_w that clears the left/right edge-rotated label
// columns (unlike the sibling pebble-another-alarm app, which only has a
// label column on the right and so left-aligns its narrow fallback -- this
// app reserves both edges, so there's no open side to align into, and stays
// centered in both cases). `single_line` is for the time-format fallback
// title (no spaces to wrap at) -- word-wrapping it would just hyphen-split
// a short value mid-digit, so it always uses the largest font, measured/
// rendered as one line regardless of length (always short enough to fit).
static GFont alarm_title_font(const char *text, int box_w, int max_h, GSize *out, bool single_line) {
  if (single_line) {
    // The time-format fallback title (no name set) has no spaces to wrap
    // at, so it must never word-wrap at all -- confirmed on-device: doing
    // so hyphen-splits it mid-digit (e.g. a 10-hour timer's "10:00:00"
    // rendered as "10:0-" / "0:00"). Rather than wrapping/hyphenating OR
    // clipping a duration too wide for one line, shrink through the same
    // font ladder, but by single-line WIDTH fit instead of wrapped height
    // -- this is paired with layout_alarm_title actually switching the
    // TextLayer's own overflow mode to GTextOverflowModeFill (no wrap) for
    // this case; measuring "as if" single-line here would otherwise be
    // undermined by the layer still word-wrapping/hyphenating at render
    // time regardless of what was measured.
    const GRect probe = GRect(0, 0, 2000, 200);
    GFont chosen = NULL;
    for (unsigned i = 0; i < sizeof(ALARM_TITLE_FONT_KEYS) / sizeof(ALARM_TITLE_FONT_KEYS[0]); i++) {
      GFont f = fonts_get_system_font(ALARM_TITLE_FONT_KEYS[i]);
      GSize sz = graphics_text_layout_get_content_size(text, f, probe, GTextOverflowModeFill, GTextAlignmentCenter);
      chosen = f; *out = sz;
      if (sz.w <= box_w) { break; }   // largest font whose single line fits box_w -> use it
    }
    return chosen;
  }
  const GRect probe = GRect(0, 0, box_w, 2000);
  GFont chosen = NULL;
  for (unsigned i = 0; i < sizeof(ALARM_TITLE_FONT_KEYS) / sizeof(ALARM_TITLE_FONT_KEYS[0]); i++) {
    GFont f = fonts_get_system_font(ALARM_TITLE_FONT_KEYS[i]);
    GSize sz = graphics_text_layout_get_content_size(
        text, f, probe, GTextOverflowModeWordWrap, GTextAlignmentCenter);
    chosen = f; *out = sz;
    if (sz.h <= max_h) { break; }   // largest font that fits -> use it (an overlong word may still get
                                    // hyphen-split by word-wrap at any of these sizes -- accepted as a
                                    // minor cosmetic wart rather than shrinking the whole title to dodge it)
  }
  return chosen;
}

// Formats the current wall-clock time into s_alarm_clock_buf and pushes it to
// s_alarm_time. Called once a second from tick_cb while the alarm window is
// up, and from layout_alarm_clock (load/refresh) -- cheap enough that there's
// no need for a separate once-a-minute tick service (this app has none).
static void refresh_alarm_clock_text(void) {
  if (!s_alarm_time) { return; }
  if (test_clock_override_get(s_alarm_clock_buf, sizeof(s_alarm_clock_buf))) {
    if (test_clock_override_invalid()) { snprintf(s_alarm_clock_buf, sizeof(s_alarm_clock_buf), "BAD"); }
    text_layer_set_text(s_alarm_time, s_alarm_clock_buf);
    return;
  }
  time_t t = time(NULL);
  struct tm *lt = localtime(&t);
  if (clock_is_24h_style()) {
    snprintf(s_alarm_clock_buf, sizeof(s_alarm_clock_buf), "%02d:%02d", lt->tm_hour, lt->tm_min);
  } else {
    int h12 = lt->tm_hour % 12; if (h12 == 0) { h12 = 12; }
    snprintf(s_alarm_clock_buf, sizeof(s_alarm_clock_buf), "%d:%02d", h12, lt->tm_min);
  }
  text_layer_set_text(s_alarm_time, s_alarm_clock_buf);
}

// Height the clock's own TextLayer needs -- measured as a single line (the
// clock text, e.g. "9:05" or "21:05", has no spaces to wrap at), unbounded
// in width (2000px probe) so this reports the font's true single-line
// height regardless of box_w, never a width-constrained one. Shared with
// layout_alarm_title so it can reserve exactly this much space at the
// bottom of the screen without duplicating this measurement -- same
// approach as the sibling pebble-another-alarm app's own
// alarm_clock_frame_height. Assumes s_alarm_clock_buf is already current
// (see refresh_alarm_clock_text).
static int alarm_clock_frame_height(void) {
  GFont cf = fonts_get_system_font(ALARM_CLOCK_FONT_KEY);
  GSize sz = graphics_text_layout_get_content_size(s_alarm_clock_buf, cf,
      GRect(0, 0, 2000, 200), GTextOverflowModeFill, GTextAlignmentLeft);
  return sz.h + 4;
}

// The current time, shown at the bottom-left of the screen, always live
// regardless of alarm type (see trigger_alarm) -- refreshed here (font/
// frame; text itself is refreshed every tick by refresh_alarm_clock_text,
// called from tick_cb). Self-contained (computes its own box width from
// the root layer's own bounds) since, unlike the title, it never needs to
// clear either edge-rotated label column -- see the ALARM_CLOCK_FONT_KEY
// comment above for why.
static void layout_alarm_clock(int wd, int h) {
  if (!s_alarm_time) { return; }
  refresh_alarm_clock_text();
  const int box_w = wd - ALARM_EDGE_LABEL_W - ALARM_CLOCK_LEFT_MARGIN;
  const int clock_h = alarm_clock_frame_height();
  text_layer_set_font(s_alarm_time, fonts_get_system_font(ALARM_CLOCK_FONT_KEY));
  text_layer_set_text_alignment(s_alarm_time, GTextAlignmentLeft);
  layer_set_frame(text_layer_get_layer(s_alarm_time), GRect(
      ALARM_CLOCK_LEFT_MARGIN, h - ALARM_CLOCK_BOTTOM_MARGIN - clock_h, box_w, clock_h));
}

// Positions "+N more" at a fixed top-centre slot (free space; the +1 min/
// Keep running edge labels only occupy the narrow side columns up there).
// Its frame height is always its create-time 28px, whether or not there's
// currently anything to show (s_alarm_sub_buf empty) -- deliberately NOT
// collapsing to 0 when empty, so the title+elapsed centering below (which
// treats this function's return value as the fixed top of the zone it
// centres within) always sits at the exact same vertical position: the one
// it would have when "+N more" IS shown. An earlier version of this
// function collapsed the reserved height to 0 when empty (to avoid biasing
// that centering downward with dead space the viewer never sees) -- but
// that meant the same title rendered at a different vertical position
// depending on whether a second alarm happened to also be pending at the
// same time, which is the more noticeable/unwanted inconsistency (per the
// sibling pebble-another-alarm app's own history of this exact tradeoff,
// and per explicit direction here): better to always match the
// "+N more shown" position than to save the small amount of vertical space
// its absence would otherwise free up.
static int layout_alarm_sub(void) {
  if (!s_alarm_sub) { return 2; }
  const int sub_y = 2;
  const int sub_h = 28;
  GRect sb = layer_get_frame(text_layer_get_layer(s_alarm_sub));
  layer_set_frame(text_layer_get_layer(s_alarm_sub), GRect(sb.origin.x, sub_y, sb.size.w, sub_h));
  return sub_y + sub_h;
}

// (Re)compute the title layer's font + frame from the current name, and the
// elapsed-overtime layer's frame right below it. The available zone runs
// from just below the "+N more" row (see layout_alarm_sub's return value)
// up to just above the bottom-left clock -- derived directly from the
// shared alarm_clock_frame_height() (same approach as the sibling
// pebble-another-alarm app's own layout_alarm_title/clock_top), rather than
// depending on layout_alarm_clock (called separately, at the end, purely to
// position the clock layer itself) having already run. "Stop"/"Keep
// running" are edge-rotated into the narrow side columns only, so they
// don't bound the centre column's vertical extent at all -- only the
// bottom-left clock's own row needs excluding from this zone, which this
// does regardless of how many rows the title wraps to. Unlike a design
// that reserves a fixed slot for the elapsed row regardless of how tall the
// title ends up, the elapsed row here is positioned dynamically right after
// however many wrapped title rows actually get used, and the two are then
// centred together as one block within the zone -- so a short title doesn't
// leave elapsed pinned far below it, and a title that needs more rows can
// still claim that space before font-shrinking is considered (see
// alarm_title_font: max_h below is the ladder's only shrink threshold, and
// it already accounts for reserving just the elapsed row's own height, not
// a larger fixed gap). The box narrows to clear the left/right edge-rotated
// label columns only once the text is actually wide enough to reach them.
// Called on load and on in-place refresh (a second timer finishing reuses
// the open alarm window).
static void layout_alarm_title(void) {
  if (!s_alarm_title || !s_alarm_window) { return; }
  GRect b = layer_get_bounds(window_get_root_layer(s_alarm_window));
  const int h = b.size.h, wd = b.size.w;
  const int elapsed_h = 26;
  const int row_gap = 2;
  const int full_w = wd - 4;
  // Real reserved width per edge, not a flat guess - see
  // edge_rotated_label_font's own comment. Same max_len formula every
  // alarm_lbl_*_update_proc passes to draw_edge_rotated_label, so this
  // measures the exact same font/size each label will actually render at.
  // Left column only ever holds "Keep running"; the right column holds
  // "+1 min" (top) and "Stop" (bottom) at different times the title's own
  // vertical zone can overlap either of, so it reserves whichever of the
  // two needs more.
  const int edge_max_len = h / 2 - 6;
  GSize edge_sz;
  // edge_rotated_label_font reports unpadded reach (see its own and
  // EDGE_LABEL_DESCENDER_PAD's comments) - that's exactly what this
  // reservation wants, no adjustment needed.
  edge_rotated_label_font("Keep running", edge_max_len, &edge_sz);
  const int left_margin = edge_sz.h;
  edge_rotated_label_font("+1 min", edge_max_len, &edge_sz);
  int right_margin = edge_sz.h;
  edge_rotated_label_font("Stop", edge_max_len, &edge_sz);
  if (edge_sz.h > right_margin) { right_margin = edge_sz.h; }
  const int narrow_w = wd - left_margin - right_margin;
  const int zone_top = layout_alarm_sub() + row_gap;
  refresh_alarm_clock_text();
  const int clock_top = h - ALARM_CLOCK_BOTTOM_MARGIN - alarm_clock_frame_height();
  const int zone_bottom = clock_top - 4;
  const int zone_h   = zone_bottom - zone_top;
  const int max_h    = zone_h - elapsed_h - row_gap;   // ceiling for the title font ladder
  GSize sz;
  GFont tf = alarm_title_font(s_alarm_title_buf, full_w, max_h, &sz, s_alarm_title_is_time);
  int box_w = full_w;
  int title_x = (wd - box_w) / 2;
  if (sz.w > narrow_w) {
    // Wrapped/measured content reaches into the edge columns at full width --
    // re-measure against the narrower box that clears them (exactly, not
    // centered within some larger reserved area, since the two margins
    // aren't necessarily equal).
    tf = alarm_title_font(s_alarm_title_buf, narrow_w, max_h, &sz, s_alarm_title_is_time);
    box_w = narrow_w;
    title_x = left_margin;
  }
  const int used_h = sz.h < max_h ? sz.h : max_h;   // clip only if even the smallest font overflows
  const int block_h = used_h + row_gap + elapsed_h;
  int block_top = zone_top + (zone_h - block_h) / 2 + ALARM_TITLE_BLOCK_VISUAL_SHIFT;
  if (block_top < zone_top) { block_top = zone_top; }   // guard: shouldn't trigger, block_h <= zone_h by construction
  const int title_y = block_top;
  const int elapsed_y = title_y + used_h + row_gap;
  text_layer_set_font(s_alarm_title, tf);
  // The time-format fallback (no name set) must never word-wrap -- see the
  // single_line branch of alarm_title_font -- so the layer's own overflow
  // mode has to track s_alarm_title_is_time here too; otherwise it would
  // still hyphen-split at render time regardless of what was measured.
  text_layer_set_overflow_mode(s_alarm_title,
      s_alarm_title_is_time ? GTextOverflowModeFill : GTextOverflowModeWordWrap);
  layer_set_frame(text_layer_get_layer(s_alarm_title), GRect(title_x, title_y, box_w, used_h + 4));
  if (s_alarm_elapsed) {
    layer_set_frame(text_layer_get_layer(s_alarm_elapsed), GRect(2, elapsed_y, wd - 4, elapsed_h));
  }
  layout_alarm_clock(wd, h);
}

static void alarm_window_load(Window *w) {
  window_set_background_color(w, GColorRed);
  Layer *root = window_get_root_layer(w);
  GRect b = layer_get_bounds(root);
  const int h = b.size.h, wd = b.size.w;

  // "+1 Min"/"Stop"/"Keep running" are plain Layers (not TextLayers): their
  // draw procs render the label rotated along the screen's edge, next to
  // the physical button it corresponds to (see draw_edge_rotated_label).
  // Sized to the full root bounds since the rotate trick needs to draw into
  // both a scratch area and the real destination column within the same
  // LayerUpdateProc, and a layer's GContext is clipped to its own frame.
  //
  // Added before every other alarm-screen layer (clock/sub/title/elapsed):
  // draw_edge_rotated_label's scratch-area trick works by capturing
  // whatever's ALREADY in the framebuffer at a fixed scratch location (see
  // its own comment) -- if any other layer had already drawn real content
  // there first (in this same redraw pass), that content would bleed
  // through the gaps in the scratch text's glyphs and get rotated/blitted
  // onto that label's destination as ghosting artifacts. Confirmed
  // on-device as a real bug once the live clock moved to the bottom-left
  // (scratch_y's own fixed position overlaps that corner): drawn after
  // these three, the clock's digits ended up ghosted onto the "Stop"
  // label's rotated destination. Drawing all three edge labels first (while
  // the screen is still blank background everywhere) and everything else
  // after eliminates this regardless of where the scratch box or any other
  // layer happens to sit.
  //
  // s_alarm_lbl_down is deliberately created/added before s_alarm_lbl_up,
  // mirroring an empirically-discovered ordering constraint in the sibling
  // pebble-another-alarm app's own edge-rotated labels (whichever rotated
  // label's draw proc runs first in a redraw pass there silently drew
  // nothing) -- kept here as a precaution; re-verify on-device/emulator and
  // reorder if any of the three labels ever comes up blank.
  s_alarm_lbl_down = layer_create(GRect(0, 0, wd, h));
  layer_set_update_proc(s_alarm_lbl_down, alarm_lbl_down_update_proc);
  layer_add_child(root, s_alarm_lbl_down);

  s_alarm_lbl_back = layer_create(GRect(0, 0, wd, h));
  layer_set_update_proc(s_alarm_lbl_back, alarm_lbl_back_update_proc);
  layer_add_child(root, s_alarm_lbl_back);

  s_alarm_lbl_up = layer_create(GRect(0, 0, wd, h));
  layer_set_update_proc(s_alarm_lbl_up, alarm_lbl_up_update_proc);
  layer_add_child(root, s_alarm_lbl_up);

  // The live current time — always shown, regardless of alarm type (see
  // trigger_alarm) — at the bottom-left of the screen, left-aligned (see
  // the ALARM_CLOCK_FONT_KEY comment for why that corner is free). Font/
  // frame are set by layout_alarm_clock (called from layout_alarm_title);
  // this initial frame is just a placeholder until that first runs. Added
  // after the three edge labels above -- see their own comment for why.
  s_alarm_time = text_layer_create(GRect(ALARM_CLOCK_LEFT_MARGIN, h - 32, wd - ALARM_EDGE_LABEL_W - ALARM_CLOCK_LEFT_MARGIN, 28));
  text_layer_set_background_color(s_alarm_time, GColorClear);
  text_layer_set_text_color(s_alarm_time, GColorWhite);
  text_layer_set_text_alignment(s_alarm_time, GTextAlignmentLeft);
  layer_add_child(root, text_layer_get_layer(s_alarm_time));

  // "+N more" — top-centre (free space; the UP/BACK labels flank it left+right).
  // Frame is (re)computed by layout_alarm_sub. Added after the three edge
  // labels, same reasoning as the clock above.
  s_alarm_sub = text_layer_create(GRect(4, 2, wd - 8, 28));
  text_layer_set_background_color(s_alarm_sub, GColorClear);
  text_layer_set_text_color(s_alarm_sub, GColorWhite);
  text_layer_set_font(s_alarm_sub, fonts_get_system_font(FONT_KEY_GOTHIC_24));
  text_layer_set_text_alignment(s_alarm_sub, GTextAlignmentCenter);
  text_layer_set_text(s_alarm_sub, s_alarm_sub_buf);
  layer_add_child(root, text_layer_get_layer(s_alarm_sub));

  // Title — large bold, centred in the zone between the +1 min and Stop
  // labels (timer name, or time if unnamed). The font auto-shrinks for
  // long, wrapping names so the text never overflows and gets clipped
  // mid-line; the frame + font are computed in layout_alarm_title() (also
  // re-run on refresh).
  s_alarm_title = text_layer_create(GRect(2, h / 2 - 36, wd - 4, 72));
  text_layer_set_background_color(s_alarm_title, GColorClear);
  text_layer_set_text_color(s_alarm_title, GColorWhite);
  text_layer_set_text_alignment(s_alarm_title, GTextAlignmentCenter);
  text_layer_set_overflow_mode(s_alarm_title, GTextOverflowModeWordWrap);
  text_layer_set_text(s_alarm_title, s_alarm_title_buf);
  layer_add_child(root, text_layer_get_layer(s_alarm_title));

  // Elapsed overtime — same font as the "+N more" label above, centred right
  // below the title. Frame is computed in layout_alarm_title() below.
  s_alarm_elapsed = text_layer_create(GRect(2, 0, wd - 4, 26));
  text_layer_set_background_color(s_alarm_elapsed, GColorClear);
  text_layer_set_text_color(s_alarm_elapsed, GColorWhite);
  text_layer_set_font(s_alarm_elapsed, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
  text_layer_set_text_alignment(s_alarm_elapsed, GTextAlignmentCenter);
  text_layer_set_text(s_alarm_elapsed, s_alarm_elapsed_buf);
  layer_add_child(root, text_layer_get_layer(s_alarm_elapsed));

  layout_alarm_title();
}

static void alarm_window_unload(Window *w) {
  alarm_buzz_stop();
  text_layer_destroy(s_alarm_title); s_alarm_title = NULL;
  text_layer_destroy(s_alarm_elapsed); s_alarm_elapsed = NULL;
  text_layer_destroy(s_alarm_sub); s_alarm_sub = NULL;
  text_layer_destroy(s_alarm_time); s_alarm_time = NULL;
  layer_destroy(s_alarm_lbl_up); s_alarm_lbl_up = NULL;
  layer_destroy(s_alarm_lbl_down); s_alarm_lbl_down = NULL;
  layer_destroy(s_alarm_lbl_back); s_alarm_lbl_back = NULL;
}

// Show the alarm for timer `idx` (the next one still awaiting acknowledgement;
// `count` is the total still pending, including this one): big name, long
// vibration, backlight on briefly. If already showing (chaining to the next
// queued timer), refreshes the text in place instead of re-pushing the window.
// Fills s_alarm_sub_buf: "+N more" when multiple alarms are queued, empty otherwise.
static void format_alarm_sub(int count) {
  if (count > 1) {
    snprintf(s_alarm_sub_buf, sizeof(s_alarm_sub_buf), "+%d more", count - 1);
  } else {
    s_alarm_sub_buf[0] = '\0';
  }
}

// Fills s_alarm_elapsed_buf with a live "+MM:SS" of how long the shown timer
// has been in overtime (ticked every second from tick_cb while the alarm
// window is on top).
static void format_alarm_elapsed(int idx) {
  if (idx < 0 || idx >= s_count) { s_alarm_elapsed_buf[0] = '\0'; return; }
  if (remaining_override_invalid(idx)) {
    snprintf(s_alarm_elapsed_buf, sizeof(s_alarm_elapsed_buf), "+BAD");
    return;
  }
  int32_t elapsed = (int32_t)(effective_now_for(idx, &s_timers[idx]) - s_timers[idx].end_time);
  if (elapsed < 0) { elapsed = 0; }
  char buf[16];
  tc_format_remaining(buf, sizeof(buf), elapsed);
  snprintf(s_alarm_elapsed_buf, sizeof(s_alarm_elapsed_buf), "+%s", buf);
}

// Belt-and-braces: the idle auto-exit timer is supposed to already be paused
// by the covered window's .disappear handler (idle_disappear/detail_disappear/
// dial_disappear) the moment the alarm covers it, but idle_fire() itself also
// refuses to close_to_watchface() while the alarm is on top (see idle_fire) -
// this .appear handler is the second half of that backstop, guaranteeing the
// timer is stopped as soon as the alarm becomes visible regardless of
// whatever was on top before it.
static void alarm_appear(Window *w) { idle_cancel(); }

static void trigger_alarm(int idx, int count) {
  if (idx < 0 || idx >= s_count) { return; }
  // A just-started timer can expire almost immediately - while the "Started"
  // confirmation screen (show_start_confirmation) is still up, racing its own
  // ~1.1s auto-close. That auto-close (confirm_timer_cb) unconditionally pops
  // the WHOLE stack, which would rip the alarm out from under the user (no
  // Stop press, so delete-on-finish never applies either) the instant it
  // fires. Cancel it here: once a real alarm needs the user's attention, the
  // confirmation's own timeout must not be the thing that dismisses it.
  if (s_confirm_timer) { app_timer_cancel(s_confirm_timer); s_confirm_timer = NULL; }
  s_alarm_idx = idx;
  Timer *t = &s_timers[idx];
  s_alarm_title_is_time = !t->name[0];
  if (t->name[0]) {
    snprintf(s_alarm_title_buf, sizeof(s_alarm_title_buf), "%s", t->name);
  } else {
    tc_format_remaining(s_alarm_title_buf, sizeof(s_alarm_title_buf), t->duration);
  }
  format_alarm_sub(count);
  format_alarm_elapsed(idx);
  light_enable_interaction();   // backlight on for the standard brief window
  alarm_buzz_start();   // repeating buzz until dismissed (cap restarts on each trigger)
  if (!s_alarm_window) {
    s_alarm_window = window_create();
    window_set_window_handlers(s_alarm_window, (WindowHandlers){
      .load = alarm_window_load, .unload = alarm_window_unload, .appear = alarm_appear });
    window_set_click_config_provider(s_alarm_window, alarm_click_config);
  }
  if (window_stack_get_top_window() == s_alarm_window) {
    // already showing (another timer finished): refresh the text in place
    if (s_alarm_title) { text_layer_set_text(s_alarm_title, s_alarm_title_buf); layout_alarm_title(); }
    if (s_alarm_sub) { text_layer_set_text(s_alarm_sub, s_alarm_sub_buf); }
    if (s_alarm_elapsed) { text_layer_set_text(s_alarm_elapsed, s_alarm_elapsed_buf); }
  } else {
    window_stack_push(s_alarm_window, true);
  }
}

// ---- 1s foreground tick: refresh running rows + catch foreground expiries ----
// Delay to the next tick: 1 s normally; with the battery saver on, until the first
// change of a shown minute (clock, time since launch, any timer) or expiry. Still
// 1 s while a countdown is in its final minute.
static uint32_t next_tick_ms(void) {
  if (!battery_saver_active()) { return 1000; }
  uint16_t ms;
  int64_t now = now_s_ms(&ms);
  int32_t next = (int32_t)(60 - now % 60) * 1000 - ms;
  int32_t launch = (60 - raw_launch_elapsed_s() % 60) * 1000 - ms;
  if (launch < next) { next = launch; }
  for (int i = 0; i < s_count; i++) {
    int32_t t = tc_saver_tick_ms(&s_timers[i], now, ms);
    if (t < next) { next = t; }
  }
  return (uint32_t)(next > 0 ? next : 0) + 20;   // land just after the change
}

static void tick_cb(void *ctx) {
  int fired = sweep_expiries();
  bool running = false;
  for (int i = 0; i < s_count; i++) { if (s_timers[i].state == TS_RUNNING) { running = true; } }
  if (running || fired) {
    reload_ui();
  }
  if (s_detail_menu && window_stack_get_top_window() == s_detail_window && s_detail_style == DSTYLE_LEGACY) {
    menu_layer_reload_data(s_detail_menu);   // retick the legacy live-time header
  }
  if (s_dial_layer && window_stack_get_top_window() == s_dial_window) {
    layer_mark_dirty(s_dial_layer);          // retick dial header + bottom bar
  }
  if (window_stack_get_top_window() == s_alarm_window) {
    if (s_alarm_sub) {
      format_alarm_sub(pending_alarm_count());
      text_layer_set_text(s_alarm_sub, s_alarm_sub_buf);
    }
    if (s_alarm_elapsed) {
      format_alarm_elapsed(s_alarm_idx);
      text_layer_set_text(s_alarm_elapsed, s_alarm_elapsed_buf);
    }
    refresh_alarm_clock_text();
  }
  if (s_main_bottom_bar_layer && window_stack_get_top_window() == s_window) {
    layer_mark_dirty(s_main_bottom_bar_layer);
  }
  if (s_detail_bottom_bar_layer && window_stack_get_top_window() == s_detail_window
      && detail_style_has_bottom_bar()) {
    layer_mark_dirty(s_detail_bottom_bar_layer);
  }
  if (fired) {
    persist_all();
    rearm_wakeup();
    show_next_pending_alarm();
  }
  overtime_cs_ensure();
  s_tick = app_timer_register(next_tick_ms(), tick_cb, NULL);
}

static void ensure_ticking(void) {
  if (s_tick) { return; }
  s_tick = app_timer_register(1000, tick_cb, NULL);
}

// ---- per-timer detail window: live-time header + Pause/Stop/+N actions ----

// After acting on a timer it re-sorts (e.g. floats to the top in MRU mode); move the
// LIST cursor to follow it to its new row so the user needn't scroll to it.
static void select_timer_row(int idx) {
  if (!s_menu) { return; }
  s_menu_selected_timer_idx = (int16_t)idx;
  int row = ml_row_for_timer_primary(idx, s_menu_selected_timer_idx);
  if (row < 0) { return; }
  int to_y = 0, to_h = 0;
  if (!ml_block_for_selection(s_menu_selected_timer_idx, &to_y, &to_h)) { return; }
  s_menu_internal_selection = true;
  menu_layer_set_selected_index(s_menu, (MenuIndex){ .section = 0, .row = (uint16_t)row },
                                MenuRowAlignNone, false);
  s_menu_internal_selection = false;
  s_menu_visual_y = (int16_t)to_y;
  s_menu_visual_h = (int16_t)to_h;
  s_menu_visual_valid = true;
  ml_reload_data();
  ml_scroll_item_bounds_into_view(to_y, to_h);
}

static int dl_clamp_step(int v, int min, int max, int delta) {
  int x = v + delta;
  if (x < min) { x = min; }
  if (x > max) { x = max; }
  return x;
}

static int dl_wrap_step(int v, int min, int max, int delta) {
  int span = max - min + 1;
  int x = (v - min + delta) % span;
  if (x < 0) { x += span; }
  return min + x;
}

static void dl_secs_to_hms(int32_t secs, int *h, int *m, int *s) {
  if (secs < 0) { secs = 0; }
  if (secs > 363599) { secs = 363599; } // 100:59:59
  *h = secs / 3600;
  *m = (secs % 3600) / 60;
  *s = secs % 60;
}

static void dl_adjust_field(int delta) {
  int h, m, s;
  dl_secs_to_hms(s_detail_edit_secs, &h, &m, &s);
  if (s_dial_field == 0) { h = dl_clamp_step(h, 0, 100, delta); }
  else if (s_dial_field == 1) { m = dl_wrap_step(m, 0, 59, delta); }
  else { s = dl_wrap_step(s, 0, 59, delta); }
  int32_t next = h * 3600 + m * 60 + s;
  s_detail_edit_secs = next;
  if (s_dial_layer) { layer_mark_dirty(s_dial_layer); }
}

static void dial_adjust_current(int delta) {
  dl_adjust_field(delta);
}

static void dial_hold_cancel(void) {
  if (s_dial_hold_timer) {
    app_timer_cancel(s_dial_hold_timer);
    s_dial_hold_timer = NULL;
  }
}

static uint32_t dial_now_ms(void) {
  time_t s_utc = 0;
  uint16_t ms = 0;
  time_ms(&s_utc, &ms);
  return (uint32_t)s_utc * 1000u + (uint32_t)ms;
}

static uint32_t dial_hold_step_interval_ms(int steps_applied) {
  (void)steps_applied;
  return 70;
}

static void dial_hold_repeat_cb(void *ctx) {
  s_dial_hold_timer = NULL;
  uint32_t now_ms = dial_now_ms();
  int guard = 0;
  while ((int32_t)(now_ms - s_dial_hold_next_due_ms) >= 0 && guard < 512) {
    dial_adjust_current(s_dial_hold_delta);
    s_dial_hold_steps++;
    s_dial_hold_next_due_ms += dial_hold_step_interval_ms(s_dial_hold_steps);
    guard++;
  }
  s_dial_hold_timer = app_timer_register(DIAL_HOLD_POLL_MS, dial_hold_repeat_cb, NULL);
}

static void dial_hold_begin_common(int delta) {
  idle_reset();
  s_dial_hold_delta = delta;
  dial_adjust_current(delta); // first step at long-click delay (200ms)
  s_dial_hold_steps = 1;
  dial_hold_cancel();
  s_dial_hold_next_due_ms = dial_now_ms() + DIAL_HMS_FIRST_REPEAT_MS;
  s_dial_hold_timer = app_timer_register(DIAL_HOLD_POLL_MS, dial_hold_repeat_cb, NULL);
}

static void dial_hold_end_common(void) {
  s_dial_hold_steps = 0;
  dial_hold_cancel();
}

static void dl_draw_triangle_up_sized(GContext *gctx, int cx, int y, int hw, int hh, GColor c) {
  graphics_context_set_fill_color(gctx, c);
  graphics_context_set_stroke_color(gctx, c);
  for (int dy = 0; dy <= hh; dy++) {
    int half = (hw * dy) / hh;
    int yy = y + dy;
    graphics_draw_line(gctx, GPoint(cx - half, yy), GPoint(cx + half, yy));
  }
  graphics_draw_line(gctx, GPoint(cx - hw, y + hh), GPoint(cx, y));
  graphics_draw_line(gctx, GPoint(cx, y), GPoint(cx + hw, y + hh));
  graphics_draw_line(gctx, GPoint(cx - hw, y + hh), GPoint(cx + hw, y + hh));
}

static void dl_draw_triangle_down_sized(GContext *gctx, int cx, int y, int hw, int hh, GColor c) {
  graphics_context_set_fill_color(gctx, c);
  graphics_context_set_stroke_color(gctx, c);
  for (int dy = 0; dy <= hh; dy++) {
    int half = hw - (hw * dy) / hh;
    int yy = y + dy;
    graphics_draw_line(gctx, GPoint(cx - half, yy), GPoint(cx + half, yy));
  }
  graphics_draw_line(gctx, GPoint(cx - hw, y), GPoint(cx, y + hh));
  graphics_draw_line(gctx, GPoint(cx, y + hh), GPoint(cx + hw, y));
  graphics_draw_line(gctx, GPoint(cx - hw, y), GPoint(cx + hw, y));
}

static void dial_update_proc(Layer *layer, GContext *gctx) {
  GRect b = layer_get_bounds(layer);
  graphics_context_set_fill_color(gctx, GColorWhite);
  graphics_fill_rect(gctx, b, 0, GCornerNone);
  graphics_context_set_text_color(gctx, GColorBlack);

  char head_right[36];
  tc_format_fixed(head_right, sizeof(head_right), s_detail_edit_secs);
  GFont hf = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  const char *head_left = NULL;
  if (s_detail_style == DSTYLE_LONG_NEW) {
    if (s_detail_idx >= 0 && s_detail_idx < s_count && s_timers[s_detail_idx].name[0]) {
      head_left = s_timers[s_detail_idx].name;
    } else {
      head_left = "Duration";
    }
  }
  if (s_detail_style == DSTYLE_LONG_EXISTING && s_detail_idx >= 0 && s_detail_idx < s_count) {
    Timer *t = &s_timers[s_detail_idx];
    head_left = t->name[0] ? t->name : "<No label>";
  }
  if (head_left) {
    graphics_draw_text(gctx, head_left, hf, GRect(4, 2, b.size.w - 90, 26),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  }
  graphics_draw_text(gctx, head_right, hf, GRect(4, 2, b.size.w - 8, 26),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);

  int margin = 8;
  int gap = 6;
  int avail_w = b.size.w - margin * 2 - gap * 2;
  int bw = avail_w / 3;
  if (bw < 1) { bw = 1; }
  const int dial_extra_h = 20 + 8 + DIAL_TRI_H; // top gap + bottom gap + bottom triangle height
  int bh = (b.size.h * 28) / 100; // current baseline dial-box height
  bh = (bh * 3) / 4;              // reduce by 25%
  int max_bh = b.size.h - dial_extra_h;
  if (max_bh < 1) { max_bh = 1; }
  if (bh > max_bh) { bh = max_bh; }
  if (bh < 1) { bh = 1; }
  int dial_total_h = bh + dial_extra_h;
  int dial_top_y = (b.size.h - dial_total_h) / 2;
  int by = dial_top_y + 20;

  int h, m, s;
  dl_secs_to_hms(s_detail_edit_secs, &h, &m, &s);

  for (int i = 0; i < 3; i++) {
    GColor text_c = GColorBlack;
    int x = margin + i * (bw + gap);

    GRect box = GRect(x, by, bw, bh);
    bool selected = (i == s_dial_field);
    GColor border_c = selected ? GColorBlack : PBL_IF_COLOR_ELSE(GColorLightGray, GColorBlack);
    GColor tri_c = selected ? GColorBlack : PBL_IF_COLOR_ELSE(GColorLightGray, GColorBlack);
    int cx = x + bw / 2;
    int up_y = by - 20;
    int down_y = by + bh + 8;

    graphics_context_set_stroke_color(gctx, border_c);
    graphics_context_set_stroke_width(gctx, 3);
    graphics_draw_rect(gctx, box);

    char txt[4];
    int v = (i == 0) ? h : ((i == 1) ? m : s);
    if (i == 0) { snprintf(txt, sizeof(txt), "%d", v); }
    else { snprintf(txt, sizeof(txt), "%02d", v); }
    graphics_context_set_text_color(gctx, text_c);
    GFont num_font = fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD);
    int text_h = graphics_text_layout_get_content_size(
      txt, num_font, GRect(0, 0, bw - 4, 200), GTextOverflowModeFill, GTextAlignmentCenter).h;
    // GOTHIC reserves headroom above the caps (see multitap_keyboard.c's font ladder), so a
    // measured content box still sits low when centered; lift it back to the optical middle.
    const int rise = 5;
    const int nudge_x = (i == 0) ? 0 : 1;   // minute/second glyphs shifted 1px right
    graphics_draw_text(gctx, txt, num_font,
      GRect(x + 2 + nudge_x, by + (bh - text_h) / 2 - rise, bw - 4, text_h),
      GTextOverflowModeFill, GTextAlignmentCenter, NULL);

    dl_draw_triangle_up_sized(gctx, cx, up_y, DIAL_TRI_HW, DIAL_TRI_H, tri_c);
    dl_draw_triangle_down_sized(gctx, cx, down_y, DIAL_TRI_HW, DIAL_TRI_H, tri_c);
  }

  const int hint_h = 26;
  bool show_bottom_bar = !dial_touch_in_progress();
  int bottom_reserved = show_bottom_bar ? BOTTOM_BAR_H : 0;
  if (b.size.h >= hint_h) {
    const int hint_y = b.size.h - hint_h - 5 - bottom_reserved;
    graphics_context_set_text_color(gctx, GColorBlack);
    graphics_draw_text(gctx, "Touch opens touch dial",
      fonts_get_system_font(FONT_KEY_GOTHIC_24),
      GRect(4, hint_y, b.size.w - 8, hint_h),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }
  if (show_bottom_bar) {
    draw_bottom_bar(gctx, bottom_bar_rect_for_bounds(b));
  }
}

// Commits the currently selected duration and advances past the dial window.
// Shared by the physical-button confirm (dial_select, once all fields are set)
// and the touch dial, which reports a duration in one shot on finger liftoff.
static void dial_confirm(void) {
  if (s_dial_existing_duration_edit && s_detail_style == DSTYLE_LONG_EXISTING) {
    apply_overwrite_only(s_detail_idx, s_detail_edit_secs, NULL);
    s_dial_existing_duration_edit = false;
    if (window_stack_contains_window(s_dial_window)) {
      window_stack_remove(s_dial_window, true);
    }
    return;
  }
  s_dial_advancing = true;
  if (s_detail_style == DSTYLE_LONG_NEW) { s_new_flow_open_label_after_dial = true; }
  open_detail_window(s_detail_idx, s_detail_style);
  if (window_stack_contains_window(s_dial_window)) {
    window_stack_remove(s_dial_window, false);
  }
}

static void dial_select(ClickRecognizerRef rec, void *ctx) {
  idle_reset();
  dial_touch_enable(true);
  if (s_dial_field < 2) {
    s_dial_field++;
    if (s_dial_layer) { layer_mark_dirty(s_dial_layer); }
    return;
  }
  dial_confirm();
}

static void dial_back(ClickRecognizerRef rec, void *ctx) {
  idle_reset();
  dial_touch_enable(true);
  if (s_dial_existing_duration_edit && s_detail_style == DSTYLE_LONG_EXISTING) {
    if (s_dial_field > 0) {
      s_dial_field--;
      if (s_dial_layer) { layer_mark_dirty(s_dial_layer); }
      return;
    }
    s_dial_existing_duration_edit = false;
    if (window_stack_contains_window(s_dial_window)) {
      window_stack_remove(s_dial_window, false);
    }
    if (s_detail_window && window_stack_contains_window(s_detail_window)) {
      window_stack_remove(s_detail_window, true);
    }
    return;
  }
  if (s_dial_field > 0) {
    s_dial_field--;
    if (s_dial_layer) { layer_mark_dirty(s_dial_layer); }
    return;
  }
  if (window_stack_contains_window(s_dial_window)) {
    window_stack_remove(s_dial_window, true);
  }
}

static void dial_up(ClickRecognizerRef rec, void *ctx) {
  idle_reset();
  dial_touch_enable(true);
  dial_adjust_current(+1);
}

static void dial_down(ClickRecognizerRef rec, void *ctx) {
  idle_reset();
  dial_touch_enable(true);
  dial_adjust_current(-1);
}

static void dial_up_long_begin(ClickRecognizerRef rec, void *ctx) {
  dial_hold_begin_common(+1);
}

static void dial_up_long_end(ClickRecognizerRef rec, void *ctx) {
  dial_hold_end_common();
}

static void dial_down_long_begin(ClickRecognizerRef rec, void *ctx) {
  dial_hold_begin_common(-1);
}

static void dial_down_long_end(ClickRecognizerRef rec, void *ctx) {
  dial_hold_end_common();
}

static void dial_select_long(ClickRecognizerRef rec, void *ctx) {
  if (s_detail_style != DSTYLE_LONG_EXISTING || s_dial_existing_duration_edit) { return; }
  idle_reset();
  open_delete_confirm(DELCONF_ACTION);
}

static void dial_click_config(void *ctx) {
  window_single_click_subscribe(BUTTON_ID_SELECT, dial_select);
  window_single_click_subscribe(BUTTON_ID_BACK, dial_back);
  window_single_click_subscribe(BUTTON_ID_UP, dial_up);
  window_single_click_subscribe(BUTTON_ID_DOWN, dial_down);
  window_long_click_subscribe(BUTTON_ID_SELECT, 700, dial_select_long, NULL);
  window_long_click_subscribe(BUTTON_ID_UP, 200, dial_up_long_begin, dial_up_long_end);
  window_long_click_subscribe(BUTTON_ID_DOWN, 200, dial_down_long_begin, dial_down_long_end);
}

static void dial_window_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_dial_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_dial_layer, dial_update_proc);
  layer_add_child(root, s_dial_layer);
}

static void dial_window_unload(Window *w) {
  dial_hold_cancel();
  if (s_dial_layer) { layer_destroy(s_dial_layer); s_dial_layer = NULL; }
}

static void dl_rebuild_actions(void) {
  if (s_detail_idx < 0 || s_detail_idx >= s_count) { s_detail_act_count = 0; return; }
  Timer *t = &s_timers[s_detail_idx];
  s_detail_act_count = tc_detail_actions(t->state, s_detail_acts);
}

static const char *dl_legacy_action_label(DetailAction a) {
  switch (a) {
    case DACT_STOP:       return "Stop";
    case DACT_PAUSE:      return "Pause";
    case DACT_START:
      if (s_detail_idx >= 0 && s_detail_idx < s_count && s_timers[s_detail_idx].state == TS_PAUSED) {
        return "Resume";
      }
      return "Start";
    case DACT_PLUS:       return "+1 min";
    case DACT_MINUS:      return "-1 min";
    case DACT_RESTART:    return "Restart";
  }
  return "";
}

static uint16_t dl_num_rows(MenuLayer *ml, uint16_t section, void *ctx) {
  if (s_detail_style == DSTYLE_LEGACY) {
    dl_rebuild_actions();
    return (uint16_t)s_detail_act_count;
  }
  if (s_detail_style == DSTYLE_LONG_EXISTING) { return 5; }
  return 3;
}
static int16_t dl_cell_height(MenuLayer *ml, MenuIndex *ci, void *ctx) { return 34; }
static int16_t dl_header_height(MenuLayer *ml, uint16_t section, void *ctx) {
  // DSTYLE_LONG_EXISTING shows the label & duration as values on their own
  // rows (see dl_draw_row) instead of a separate title row.
  if (s_detail_style == DSTYLE_LONG_EXISTING) { return 0; }
  return 32;
}

// Header: timer name (left) + edited time (right); time only if unnamed.
static void dl_draw_header(GContext *gctx, const Layer *cell, uint16_t section, void *ctx) {
  if (s_detail_style == DSTYLE_LONG_EXISTING) { return; }
  if (s_detail_idx < 0 || s_detail_idx >= s_count) { return; }
  Timer *t = &s_timers[s_detail_idx];
  int32_t shown;
  int64_t overtime_ms = 0;
  bool overtime = s_detail_style == DSTYLE_LEGACY && overtime_ms_shown(s_detail_idx, &overtime_ms);
  if (s_detail_style != DSTYLE_LEGACY) {
    shown = s_detail_edit_secs;
  } else if (overtime) {
    shown = -(int32_t)(overtime_ms / 1000);
  } else if (!remaining_override_get(s_detail_idx, &shown)) {
    shown = tc_remaining_now(t, now_s());
  }
  char rem_head[36];
  if (s_detail_style == DSTYLE_LEGACY && remaining_override_invalid(s_detail_idx)) {
    snprintf(rem_head, sizeof(rem_head), "BAD");
  } else if (overtime && overtime_format_cs(rem_head, sizeof(rem_head), s_detail_idx, overtime_ms, OVERTIME_CS_MENU_ACTIVE_S)) {
    // rem_head is filled in
  } else {
    tc_format_remaining(rem_head, sizeof(rem_head), shown);
  }
  if (s_detail_style == DSTYLE_LEGACY && timer_seconds_hidden(t)) {
    mask_seconds(rem_head);
  }
  const char *title = t->name[0] ? t->name : "<No label>";
  GRect b = layer_get_bounds(cell);
  GFont f = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  graphics_context_set_text_color(gctx, GColorBlack);
  if (s_detail_style == DSTYLE_LONG_NEW) {
    graphics_draw_text(gctx, title, f, GRect(4, 3, b.size.w - 92, 26),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    graphics_draw_text(gctx, rem_head, f, GRect(4, 3, b.size.w - 8, 26),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
    return;
  }
  graphics_draw_text(gctx, title, f, GRect(4, 3, b.size.w - 92, 26),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_draw_text(gctx, rem_head, f, GRect(4, 3, b.size.w - 8, 26),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
}

static void dl_draw_row(GContext *gctx, const Layer *cell, MenuIndex *ci, void *ctx) {
  const char *label = "";
  const char *value = NULL;   // non-NULL => draw as a key (left) / value (right) row
  static char value_buf[NAME_LEN + 1];
  if (s_detail_style == DSTYLE_LEGACY) {
    if (ci->row >= s_detail_act_count) { return; }
    label = dl_legacy_action_label(s_detail_acts[ci->row]);
  } else {
    if (s_detail_style == DSTYLE_LONG_EXISTING) {
      Timer *t = (s_detail_idx >= 0 && s_detail_idx < s_count) ? &s_timers[s_detail_idx] : NULL;
      if (ci->row == 0) {
        label = "Duration";
        tc_format_remaining(value_buf, sizeof(value_buf), s_detail_edit_secs);
        value = value_buf;
      }
      else if (ci->row == 1) {
        label = "Label";
        value = (t && t->name[0]) ? t->name : "<none>";
      }
      else if (ci->row == 2) {
        label = "After finished";
        value = (t && s_delete_on_finish[s_detail_idx]) ? "Delete" : "Save";
      }
      else if (ci->row == 3) {
        label = "Vibration";
        value = (t && s_vibration_enabled[s_detail_idx]) ? "On" : "Off";
      }
      else if (ci->row == 4) {
        label = "Sound";
        value = (t && s_sound_enabled[s_detail_idx]) ? "On" : "Off";
      }
      else { return; }
    } else {
      return;
    }
  }
  GRect b = layer_get_bounds(cell);
  GFont f = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  int16_t y = (b.size.h - 26) / 2;
  if (value) {
    // Key gets a narrower box so a long value never overlaps it; value hugs
    // the right edge in a near-full-width box, growing left only as needed.
    graphics_draw_text(gctx, label, f, GRect(6, y, b.size.w - 90, 26),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    graphics_draw_text(gctx, value, f, GRect(6, y, b.size.w - 12, 26),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
    return;
  }
  graphics_draw_text(gctx, label, f, GRect(6, y, b.size.w - 12, 26),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void start_as_new(int32_t secs, bool save_to_phone, const char *name); // defined below
static void apply_overwrite_only(int idx, int32_t secs, const char *name);    // defined below
static void send_add_timer(int32_t secs, const char *name, uint32_t id); // defined below (phone sync)
static void send_update_timer(int32_t idx, int32_t secs, const char *name); // defined below (phone sync)
static void create_new_timer(void);                // defined below ("+ New timer" row)
static void open_delete_confirm(DelConfirmKind kind); // defined below (delete path)
static void send_delete_timer(int32_t idx);        // defined below (delete path)
static void show_start_confirmation(int idx);      // defined below (auto-return tail)
static void open_label_input_for_new_timer(int idx); // defined below

static void dl_select(MenuLayer *ml, MenuIndex *ci, void *ctx) {
  idle_reset();
  int idx = s_detail_idx;
  if (idx < 0 || idx >= s_count) { return; }
  if (s_detail_style == DSTYLE_LEGACY) {
    dl_rebuild_actions();
    if (ci->row >= s_detail_act_count) { return; }
    DetailAction a = s_detail_acts[ci->row];
    Timer *t = &s_timers[idx];
    switch (a) {
      case DACT_PAUSE:
        {
          uint16_t ms;
          int64_t now = now_s_ms(&ms);
          tc_pause_ms(t, now, ms);
        }
        persist_all();
        rearm_wakeup();
        ensure_ticking();
        reload_ui();
        select_timer_row(idx);
        window_stack_remove(s_detail_window, true);
        break;
      case DACT_START:
        {
        bool was_paused = (t->state == TS_PAUSED);
        // A paused resume uses `remaining` as-is, even if negative - that's
        // an overtime offset being preserved, so resuming re-enters overtime
        // at the same point instead of snapping back to a fresh duration.
        // An idle timer starts from `remaining` too (tuned with +/- before
        // starting), falling back to the full duration when unset/zero.
        int32_t base = t->remaining;
        if (!was_paused && base < 1) { base = t->duration; }
        if (was_paused && base <= 0) {
          uint16_t ms;
          int64_t now = now_s_ms(&ms);
          tc_resume_overtime(t, now, ms);
        } else {
          start_with_secs(t, launch_adjust_start_secs_for_timer(t, base));
        }
        ensure_unnamed_star(idx);
        if (idx == s_new_timer_idx) {
          send_add_timer(t->duration, t->name, t->id);
          s_new_timer_idx = -1;
        }
        StartTailResult str = finish_start_tail(idx);
        if (str == START_FIRED) {
          // An immediate re-fire (overtime right from the start) pushed the
          // alarm on top of this still-open detail window instead of
          // reloading it - without this it would resurface showing stale
          // pre-Start action labels once the alarm is dismissed.
          menu_layer_reload_data(s_detail_menu);
          break;
        }
        if (was_paused) { window_stack_remove(s_detail_window, true); }
        else if (start_returns_to_watchface(idx)) { show_start_confirmation(idx); }
        else { menu_layer_reload_data(s_detail_menu); }
        break;
        }
      case DACT_STOP: {
        bool was_delete_on_finish = s_delete_on_finish[idx];
        if (was_delete_on_finish) { remove_timer_at(idx); }
        else { tc_reset(t, now_s()); }
        persist_all();
        rearm_wakeup();
        reload_ui();
        if (!was_delete_on_finish) { select_timer_row(idx); }
        if (s_auto_return_stop) { close_to_watchface(); }
        else { window_stack_remove(s_detail_window, true); }
        break;
      }
      case DACT_PLUS:
      case DACT_MINUS: {
        int32_t secs = (a == DACT_PLUS) ? 60 : -60;
        if (idx == s_new_timer_idx && t->state == TS_IDLE) {
          int32_t d = t->duration + secs;
          if (d < 60) { d = 60; }
          t->duration = d; t->remaining = d; t->last_used = now_s();
          reload_ui(); menu_layer_reload_data(s_detail_menu);
          break;
        }
        if (t->state == TS_RUNNING || t->state == TS_PAUSED) {
          tc_add(t, secs, now_s());
        } else {
          int32_t r = t->remaining + secs;
          if (r < 60) { r = 60; }
          t->remaining = r;
          t->last_used = now_s();
        }
        persist_all();
        rearm_wakeup();
        ensure_ticking();
        reload_ui(); menu_layer_reload_data(s_detail_menu);
        break;
      }
      case DACT_RESTART: {
        start_with_secs(t, t->duration);
        finish_start_tail(idx);
        select_timer_row(idx);
        window_stack_remove(s_detail_window, true);
        break;
      }
    }
    return;
  }
  if (s_detail_style == DSTYLE_LONG_EXISTING) {
    if (ci->row == 0) { // Duration
      s_dial_existing_duration_edit = true;
      s_detail_advancing = true;
      open_dial_window(idx, DSTYLE_LONG_EXISTING);
      return;
    }
    if (ci->row == 1) { // Label
      open_label_input_for_new_timer(idx);
      return;
    }
    if (ci->row == 2) { // After finished: Delete/Save (toggle)
      Timer *t = &s_timers[idx];
      if (s_delete_on_finish[idx]) {
        // Delete -> Save needs no confirmation: it only keeps more, never
        // destroys anything, so it can apply immediately.
        s_delete_on_finish[idx] = false;
        t->custom = true;
        send_add_timer(t->duration, t->name, t->id);   // now "kept": add it to the phone
        persist_all();
        if (s_detail_menu) { menu_layer_reload_data(s_detail_menu); }
      } else {
        // Save -> Delete: confirm first. Nothing changes until the confirm
        // menu is actually accepted (see del_confirm_do).
        bool overtime = tc_is_overtime(t, now_s());
        open_delete_confirm((t->state == TS_IDLE || overtime) ? DELCONF_TOGGLE_STOPPED : DELCONF_TOGGLE_RUNNING);
      }
    }
    if (ci->row == 3) { // Vibration: On/Off (toggle)
      s_vibration_enabled[idx] = !s_vibration_enabled[idx];
      persist_all();
      if (s_detail_menu) { menu_layer_reload_data(s_detail_menu); }
    }
    if (ci->row == 4) { // Sound: On/Off (toggle)
      s_sound_enabled[idx] = !s_sound_enabled[idx];
      persist_all();
      if (s_detail_menu) { menu_layer_reload_data(s_detail_menu); }
    }
    return;
  }
}

static void detail_up_click(ClickRecognizerRef rec, void *ctx) {
  idle_reset();
  if (!s_detail_menu) { return; }
  menu_layer_set_selected_next(s_detail_menu, true, MenuRowAlignNone, true);
}

static void detail_down_click(ClickRecognizerRef rec, void *ctx) {
  idle_reset();
  if (!s_detail_menu) { return; }
  menu_layer_set_selected_next(s_detail_menu, false, MenuRowAlignNone, true);
}

static void detail_select_click(ClickRecognizerRef rec, void *ctx) {
  if (!s_detail_menu) { return; }
  MenuIndex sel = menu_layer_get_selected_index(s_detail_menu);
  dl_select(s_detail_menu, &sel, NULL);
}

static void detail_back_click(ClickRecognizerRef rec, void *ctx) {
  idle_reset();
  if (s_detail_window && window_stack_contains_window(s_detail_window)) {
    window_stack_remove(s_detail_window, true);
  }
}

static void detail_click_config(void *ctx) {
  window_single_click_subscribe(BUTTON_ID_SELECT, detail_select_click);
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 100 /*ms*/, detail_up_click);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 100 /*ms*/, detail_down_click);
  window_single_click_subscribe(BUTTON_ID_BACK, detail_back_click);
}

static void new_timer_label_result(const char *text, void *context) {
  int idx = (int)(intptr_t)context;
  s_label_target_idx = -1;
  s_detail_advancing = false;
  if (idx < 0 || idx >= s_count) { return; }
  if (s_label_return_style == DSTYLE_LONG_NEW && !text) {
    if (s_new_timer_idx >= 0 && s_new_timer_idx < s_count
        && s_new_timer_idx == idx && s_timers[s_new_timer_idx].state == TS_IDLE) {
      remove_timer_at(s_new_timer_idx);
      s_new_timer_idx = -1;
      reload_ui();
    }
    if (s_detail_window && window_stack_contains_window(s_detail_window)) {
      window_stack_remove(s_detail_window, true);
    }
    return;
  }
  if (s_label_return_style == DSTYLE_LONG_EXISTING) {
    if (text) {
      apply_overwrite_only(idx, s_timers[idx].duration, text);
    } else if (s_detail_window && window_stack_contains_window(s_detail_window)) {
      window_stack_remove(s_detail_window, true);
    }
    return;
  }
  if (text) {
    Timer *t = &s_timers[idx];
    if (text[0]) {
      strncpy(t->name, text, NAME_LEN);
      t->name[NAME_LEN] = '\0';
    } else {
      t->name[0] = '\0';
    }
    t->last_used = now_s();
    if (s_label_return_style == DSTYLE_LONG_NEW) {
      // New-timer flow: no Run/Save menu. Starts immediately unless "Run timer
      // when created" is off, in which case it's left idle for a manual start.
      // Phone-sync it when the effective mode is "Save" (After finished).
      t->duration = s_detail_edit_secs;
      t->remaining = s_detail_edit_secs;
      t->custom = true;
      StartTailResult str = START_OK;
      if (s_run_on_create) {
        start_with_secs(t, launch_adjust_start_secs(s_detail_edit_secs));
        // Pop this (now-stale, to-be-started-draft-only) detail window before
        // finish_start_tail() runs its course - it may push either the alarm
        // screen (an immediate re-fire) on top, and leaving this window
        // underneath would resurface it as a blank, scrollable 3-row menu once
        // that's dismissed.
        if (s_detail_window && window_stack_contains_window(s_detail_window)) {
          window_stack_remove(s_detail_window, true);
        }
        str = finish_start_tail(idx);
      }
      assign_unnamed_star_for_duration(idx, t->duration);
      if (!s_run_on_create) {
        // finish_start_tail() (above) is what persists and rebuilds s_order/reloads
        // the menu - skipping it here (run-on-create off) left the just-assigned
        // unnamed-timer star unreflected in s_order (same staleness class as the
        // touch-created path in start_as_new) and the row unpersisted until some
        // later action. Do the same persist+reload here, minus the sweep/alarm
        // steps that only apply to a just-started timer. Not running yet, so no
        // wakeup is at stake - a bare rearm_wakeup() (for other running timers)
        // is enough.
        persist_all(); rearm_wakeup(); ensure_ticking(); reload_ui();
      }
      if (!s_delete_on_finish[idx]) { send_add_timer(t->duration, t->name, t->id); }
      s_new_timer_idx = -1;
      if (str == START_FIRED) { return; }   // s_detail_window already popped above
      select_timer_row(idx);
      if (s_run_on_create && start_returns_to_watchface(idx)) { show_start_confirmation(idx); }
      else if (s_detail_window && window_stack_contains_window(s_detail_window)) {
        window_stack_remove(s_detail_window, true);
      }
      return;
    }
    assign_unnamed_star_for_duration(idx, t->duration);
    if (s_detail_window && window_stack_contains_window(s_detail_window)) {
      s_detail_idx = idx;
      s_detail_style = s_label_return_style;
      if (s_detail_menu) { menu_layer_reload_data(s_detail_menu); }
    }
    reload_ui();
  }
}

static void open_label_input_for_new_timer(int idx) {
  if (idx < 0 || idx >= s_count) { return; }
  s_label_target_idx = idx;
  s_label_return_style = s_detail_style;
  const char *initial = (s_timers[idx].name[0] != 0) ? s_timers[idx].name : NULL;
  s_detail_advancing = true;
  multitap_keyboard_window_push_ex(new_timer_label_result, initial, NAME_LEN, (void *)(intptr_t)idx);
}

static void new_flow_open_label_cb(void *ctx) {
  (void)ctx;
  s_new_flow_label_timer = NULL;
  int idx = s_new_flow_label_idx;
  s_new_flow_label_idx = -1;
  if (idx >= 0 && idx < s_count && s_detail_style == DSTYLE_LONG_NEW) {
    if (s_keyboard_on_new_timer) {
      open_label_input_for_new_timer(idx);
    } else {
      // Keyboard disabled: commit the draft with an empty label, same path as
      // confirming the keyboard with no text entered.
      s_label_return_style = s_detail_style;
      new_timer_label_result("", (void *)(intptr_t)idx);
    }
  }
}

static void main_bottom_bar_update_proc(Layer *layer, GContext *gctx) {
  draw_bottom_bar(gctx, layer_get_bounds(layer));
}

static void detail_bottom_bar_update_proc(Layer *layer, GContext *gctx) {
  draw_bottom_bar(gctx, layer_get_bounds(layer));
}

static void detail_apply_layout(void) {
  if (!s_detail_window || !s_detail_menu) { return; }
  Layer *root = window_get_root_layer(s_detail_window);
  GRect bounds = layer_get_bounds(root);
  bool show_bar = detail_style_has_bottom_bar();
  GRect menu_bounds = bounds;
  if (show_bar) { menu_bounds.size.h = bottom_bar_top_for_bounds(bounds); }
  layer_set_frame(menu_layer_get_layer(s_detail_menu), menu_bounds);
  if (s_detail_bottom_bar_layer) {
    layer_set_frame(s_detail_bottom_bar_layer, bottom_bar_rect_for_bounds(bounds));
    layer_set_hidden(s_detail_bottom_bar_layer, !show_bar);
    if (show_bar) { layer_mark_dirty(s_detail_bottom_bar_layer); }
  }
}

static void detail_window_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  GRect bounds = layer_get_bounds(root);
  GRect menu_bounds = bounds;
  if (detail_style_has_bottom_bar()) { menu_bounds.size.h = bottom_bar_top_for_bounds(bounds); }
  s_detail_menu = menu_layer_create(menu_bounds);
  menu_layer_set_callbacks(s_detail_menu, NULL, (MenuLayerCallbacks){
    .get_num_rows = dl_num_rows,
    .get_cell_height = dl_cell_height,
    .get_header_height = dl_header_height,
    .draw_header = dl_draw_header,
    .draw_row = dl_draw_row,
    .select_click = dl_select,
  });
  menu_layer_set_normal_colors(s_detail_menu, GColorWhite, GColorBlack);
  menu_layer_set_highlight_colors(s_detail_menu, GColorBlack, GColorWhite);
  window_set_click_config_provider(w, detail_click_config);
  layer_add_child(root, menu_layer_get_layer(s_detail_menu));
  s_detail_bottom_bar_layer = layer_create(bottom_bar_rect_for_bounds(bounds));
  layer_set_update_proc(s_detail_bottom_bar_layer, detail_bottom_bar_update_proc);
  layer_set_hidden(s_detail_bottom_bar_layer, !detail_style_has_bottom_bar());
  layer_add_child(root, s_detail_bottom_bar_layer);
}

static void detail_window_unload(Window *w) {
  if (s_detail_bottom_bar_layer) { layer_destroy(s_detail_bottom_bar_layer); s_detail_bottom_bar_layer = NULL; }
  menu_layer_destroy(s_detail_menu); s_detail_menu = NULL;
}

static uint16_t del_num_rows(MenuLayer *ml, uint16_t section, void *ctx) { return 2; }
static int16_t del_cell_height(MenuLayer *ml, MenuIndex *ci, void *ctx) { return 34; }

static void del_draw_row(GContext *gctx, const Layer *cell, MenuIndex *ci, void *ctx) {
  const char *label = "Cancel";
  if (ci->row == 0) {
    label = (s_del_confirm_kind == DELCONF_TOGGLE_RUNNING) ? "Delete after finished" : "Delete";
  }
  GRect b = layer_get_bounds(cell);
  GFont f = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  int16_t y = (b.size.h - 26) / 2;
  graphics_draw_text(gctx, label, f, GRect(6, y, b.size.w - 12, 26),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

// Row 0 ("Delete" / "Delete after finished"): nothing was changed before this
// point (see the row-2 toggle in dl_select and DELCONF_ACTION's direct-delete
// trigger in dial_select_long) -- confirming is what actually applies it.
static void del_confirm_do(void) {
  int idx = s_detail_idx;
  if (idx < 0 || idx >= s_count) {
    window_stack_remove(s_del_window, false);
    return;
  }
  if (s_del_confirm_kind == DELCONF_TOGGLE_RUNNING) {
    // Still running: only flip the flag and drop it from the phone now --
    // deletion itself is deferred to that timer's natural finish/stop.
    s_delete_on_finish[idx] = true;
    send_delete_timer(idx);
    persist_all();
    window_stack_remove(s_del_window, false);
    if (s_detail_menu) { menu_layer_reload_data(s_detail_menu); }
    return;
  }
  // DELCONF_ACTION or DELCONF_TOGGLE_STOPPED: delete right now. A
  // TOGGLE_STOPPED confirm always still has it phone-synced (it was on
  // "Save" until this moment), so always tell the phone to drop it too.
  bool already_off_phone = (idx == s_new_timer_idx) ||
    (s_del_confirm_kind == DELCONF_ACTION && s_delete_on_finish[idx]);
  if (already_off_phone) { s_new_timer_idx = -1; }
  else { send_delete_timer(idx); }
  remove_timer_at(idx);
  persist_all();
  rearm_wakeup();
  reload_ui();
  s_detail_idx = -1;
  window_stack_remove(s_del_window, false);
  if (s_dial_window && window_stack_contains_window(s_dial_window)) {
    window_stack_remove(s_dial_window, false);
  }
  window_stack_remove(s_detail_window, true);
}

// Row 1 ("Cancel") or BACK. For the toggle-triggered kinds nothing has
// changed yet, so canceling is just dismissing the confirm menu.
static void del_confirm_cancel(void) {
  window_stack_remove(s_del_window, false);
  if (s_del_confirm_kind == DELCONF_ACTION && s_detail_style == DSTYLE_LONG_EXISTING) {
    if (s_dial_window && window_stack_contains_window(s_dial_window)) {
      window_stack_remove(s_dial_window, false);
    }
    if (s_detail_window && window_stack_contains_window(s_detail_window)) {
      window_stack_remove(s_detail_window, true);
    }
  }
}

static void del_menu_select(MenuLayer *ml, MenuIndex *ci, void *ctx) {
  if (ci->row == 0) { del_confirm_do(); } else { del_confirm_cancel(); }
}

static void del_select_click(ClickRecognizerRef rec, void *ctx) {
  if (!s_del_menu) { return; }
  MenuIndex sel = menu_layer_get_selected_index(s_del_menu);
  del_menu_select(s_del_menu, &sel, NULL);
}

static void del_up_click(ClickRecognizerRef rec, void *ctx) {
  if (!s_del_menu) { return; }
  menu_layer_set_selected_next(s_del_menu, true, MenuRowAlignNone, true);
}

static void del_down_click(ClickRecognizerRef rec, void *ctx) {
  if (!s_del_menu) { return; }
  menu_layer_set_selected_next(s_del_menu, false, MenuRowAlignNone, true);
}

static void del_menu_back_click(ClickRecognizerRef rec, void *ctx) {
  del_confirm_cancel();
}

static void del_click_config(void *ctx) {
  window_single_click_subscribe(BUTTON_ID_SELECT, del_select_click);
  window_single_click_subscribe(BUTTON_ID_UP, del_up_click);
  window_single_click_subscribe(BUTTON_ID_DOWN, del_down_click);
  window_single_click_subscribe(BUTTON_ID_BACK, del_menu_back_click);
}

static void del_window_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_del_menu = menu_layer_create(layer_get_bounds(root));
  menu_layer_set_callbacks(s_del_menu, NULL, (MenuLayerCallbacks){
    .get_num_rows = del_num_rows,
    .get_cell_height = del_cell_height,
    .draw_row = del_draw_row,
    .select_click = del_menu_select,
  });
  menu_layer_set_normal_colors(s_del_menu, GColorWhite, GColorBlack);
  menu_layer_set_highlight_colors(s_del_menu, GColorBlack, GColorWhite);
  window_set_click_config_provider(w, del_click_config);
  layer_add_child(root, menu_layer_get_layer(s_del_menu));
}

static void del_window_unload(Window *w) {
  menu_layer_destroy(s_del_menu); s_del_menu = NULL;
}

static void open_delete_confirm(DelConfirmKind kind) {
  if (s_detail_idx < 0 || s_detail_idx >= s_count) { return; }
  s_del_confirm_kind = kind;
  if (!s_del_window) {
    s_del_window = window_create();
    window_set_window_handlers(s_del_window, (WindowHandlers){
      .load = del_window_load, .unload = del_window_unload });
  }
  s_detail_advancing = true;
  window_stack_push(s_del_window, true);
}

static void ml_draw_state_icon(GContext *gctx, int x, int y, TimerState st, GColor color); // defined below
static void ml_draw_arrow_progress(GContext *gctx, GRect box, float frac, GColor outline, GColor fill); // defined below
static void ml_row_colors(const Timer *t, bool selected, int64_t now, GColor *bg, GColor *fg); // defined below
static void ml_draw_primary_line(GContext *gctx, GRect b, const Timer *t, GColor fg); // defined below
static void ml_draw_detail_line(GContext *gctx, GRect b, const Timer *t, GColor fg); // defined below

// Leaving the detail window: stop the idle timer AND discard an un-started draft
// new timer (BACK without Start/Save). A committed timer has s_new_timer_idx == -1,
// so this never discards a started/saved timer.
static void detail_disappear(Window *w) {
  idle_cancel();
  bool advancing = s_detail_advancing;
  s_detail_advancing = false;
  if (advancing) { return; }
  if (s_new_timer_idx >= 0 && s_new_timer_idx == s_detail_idx
      && s_new_timer_idx < s_count && s_timers[s_new_timer_idx].state == TS_IDLE) {
    remove_timer_at(s_new_timer_idx);
    s_new_timer_idx = -1;
    reload_ui();
  }
}

static void detail_appear(Window *w) {
  idle_appear(w);
  if (!s_new_flow_open_label_after_dial) { return; }
  s_new_flow_open_label_after_dial = false;
  if (s_detail_style == DSTYLE_LONG_NEW && s_detail_idx >= 0 && s_detail_idx < s_count) {
    s_new_flow_label_idx = s_detail_idx;
    if (s_new_flow_label_timer) { app_timer_cancel(s_new_flow_label_timer); }
    s_new_flow_label_timer = app_timer_register(10, new_flow_open_label_cb, NULL);
  }
}

static void dial_appear(Window *w) {
  idle_appear(w);
  dial_touch_create(window_get_root_layer(w), dial_touch_selected, note_user_input);
  dial_touch_enable(true);
}

static void dial_disappear(Window *w) {
  idle_cancel();
  dial_touch_enable(false);
  dial_touch_destroy();
  dial_hold_cancel();
  if (s_dial_touch_confirm_timer) {
    app_timer_cancel(s_dial_touch_confirm_timer);
    s_dial_touch_confirm_timer = NULL;
  }
  bool advancing = s_dial_advancing;
  s_dial_advancing = false;
  if (!window_stack_contains_window(s_dial_window)) { s_dial_existing_duration_edit = false; }
  if (advancing) { return; }
  if (s_new_timer_idx >= 0 && s_new_timer_idx == s_detail_idx
      && s_new_timer_idx < s_count && s_timers[s_new_timer_idx].state == TS_IDLE) {
    remove_timer_at(s_new_timer_idx);
    s_new_timer_idx = -1;
    reload_ui();
  }
}

static void open_detail_window(int timer_idx, DetailStyle style) {
  s_detail_idx = timer_idx;
  s_detail_style = style;
  if (timer_idx >= 0 && timer_idx < s_count) {
    Timer *t = &s_timers[timer_idx];
    if (style == DSTYLE_LEGACY) {
      int32_t rem = tc_remaining_now(t, effective_now_for(timer_idx, t));
      s_detail_edit_secs = rem >= 1 ? rem : t->duration;
    } else if (style == DSTYLE_LONG_EXISTING) {
      s_detail_edit_secs = t->duration;
    }
    if (s_detail_edit_secs < 0) { s_detail_edit_secs = 0; }
  }
  if (!s_detail_window) {
    s_detail_window = window_create();
    window_set_window_handlers(s_detail_window, (WindowHandlers){
      .load = detail_window_load, .unload = detail_window_unload,
      .appear = detail_appear, .disappear = detail_disappear });
  }
  // Idempotent: if it is already on the stack (e.g. it was open under the alarm when
  // a timer expired), just refresh it instead of pushing it a second time.
  if (window_stack_contains_window(s_detail_window)) {
    detail_apply_layout();
    if (s_detail_menu) { menu_layer_reload_data(s_detail_menu); }
  } else {
    window_stack_push(s_detail_window, true);
  }
}

static void open_dial_window(int timer_idx, DetailStyle style) {
  s_detail_idx = timer_idx;
  s_detail_style = style;
  if (style != DSTYLE_LONG_EXISTING) { s_dial_existing_duration_edit = false; }
  s_dial_field = 1; // minute first on all platforms
  if (timer_idx >= 0 && timer_idx < s_count) {
    Timer *t = &s_timers[timer_idx];
    if (style == DSTYLE_LONG_NEW) { s_detail_edit_secs = 60; }
    else { s_detail_edit_secs = t->duration; } // existing timer edit: start from current duration
    if (s_detail_edit_secs < 0) { s_detail_edit_secs = 0; }
  }
  if (!s_dial_window) {
    s_dial_window = window_create();
    window_set_window_handlers(s_dial_window, (WindowHandlers){
      .load = dial_window_load, .unload = dial_window_unload,
      .appear = dial_appear, .disappear = dial_disappear });
    window_set_click_config_provider(s_dial_window, dial_click_config);
  }
  if (window_stack_contains_window(s_dial_window)) {
    if (s_dial_layer) { layer_mark_dirty(s_dial_layer); }
  } else {
    window_stack_push(s_dial_window, true);
  }
}

static void dial_touch_confirm_cb(void *data) {
  s_dial_touch_confirm_timer = NULL;
  dial_confirm();
}

static void dial_touch_selected(uint8_t hours, uint8_t minutes, uint8_t seconds) {
  int h = (int)hours;
  int m = (int)minutes;
  int s = (int)seconds;
  if (h > 100) { h = 100; }
  m = ((m % 60) + 60) % 60;
  s = ((s % 60) + 60) % 60;
  s_detail_edit_secs = h * 3600 + m * 60 + s;
  if (s_dial_layer) { layer_mark_dirty(s_dial_layer); }
  // New-timer and existing-timer-duration-edit flows: the touch dial reports
  // a duration in one shot on finger liftoff, so that alone is enough to
  // confirm - unlike the physical dial, which needs an explicit SELECT once
  // all hour/minute/second fields have been stepped through.
  //
  // This callback fires from inside the touch dial's own touch-event handler
  // (touch_dial/touch.c's handle_touch_event), which still has work left to
  // do after invoking it (clearing its selection state, tearing down its
  // animation). Confirming synchronously here would tear down the dial
  // window - and with it the touch dial's layer, via dial_disappear's
  // dial_touch_destroy() - out from under that still-executing handler,
  // a use-after-free that only reliably crashed on real hardware. Defer the
  // confirm to a fresh app timer so it runs after that handler has returned.
  if (s_detail_style == DSTYLE_LONG_NEW
      || (s_detail_style == DSTYLE_LONG_EXISTING && s_dial_existing_duration_edit)) {
    if (s_dial_touch_confirm_timer) { app_timer_cancel(s_dial_touch_confirm_timer); }
    s_dial_touch_confirm_timer = app_timer_register(10, dial_touch_confirm_cb, NULL);
  }
}

static void main_touch_label_result(const char *text, void *context) {
  (void)context;
  if (!text) { return; }   // cancelled: abort creation entirely, nothing to undo yet
  start_as_new(s_main_touch_secs, !s_default_finish_delete, text[0] ? text : NULL);
}

static void main_touch_confirm_cb(void *data) {
  s_main_touch_confirm_timer = NULL;
  if (s_keyboard_on_main_touch) {
    multitap_keyboard_window_push_ex(main_touch_label_result, NULL, NAME_LEN, NULL);
    return;
  }
  start_as_new(s_main_touch_secs, !s_default_finish_delete, NULL);
}

// start_as_new() may push the "Started" confirmation window (or otherwise
// tear down the main window), which destroys the touch dial's layer via
// main_disappear -> dial_touch_destroy(). This callback fires from inside
// touch_dial/touch.c's own touch-event handler, which still has work left to
// do (finish()) after this returns - tearing the layer down synchronously
// here is the same use-after-free class as dial_touch_selected's deferral
// below. Defer to a fresh app timer so it runs after that handler returns.
static void main_touch_selected(uint8_t hours, uint8_t minutes, uint8_t seconds) {
  int h = (int)hours;
  int m = (int)minutes;
  int s = (int)seconds;
  if (h > 100) { h = 100; }
  m = ((m % 60) + 60) % 60;
  s = ((s % 60) + 60) % 60;
  s_main_touch_secs = h * 3600 + m * 60 + s;
  if (s_main_touch_confirm_timer) { app_timer_cancel(s_main_touch_confirm_timer); }
  s_main_touch_confirm_timer = app_timer_register(10, main_touch_confirm_cb, NULL);
}

// ---- MenuLayer callbacks ----
typedef enum {
  ML_ROW_TIMER_PRIMARY = 0,
  ML_ROW_TIMER_DETAIL,
  ML_ROW_NEW
} MlRowKind;

typedef struct {
  MlRowKind kind;
  int timer_idx; // valid for TIMER_* rows
} MlRowInfo;

#define ML_ROW_H_PRIMARY 32
#define ML_ROW_H_DETAIL  28
static int16_t ml_row_height_for_kind(MlRowKind kind) {
  return (kind == ML_ROW_TIMER_DETAIL) ? ML_ROW_H_DETAIL : ML_ROW_H_PRIMARY;
}

static bool ml_timer_shows_detail(int idx, int selected_idx) {
  (void)selected_idx;
  if (idx < 0 || idx >= s_count) { return false; }
  TimerState st = s_timers[idx].state;
  return (st == TS_RUNNING || st == TS_PAUSED);
}

static bool ml_row_info_for(uint16_t row, int selected_idx, MlRowInfo *out) {
  if (row == 0) { out->kind = ML_ROW_NEW; out->timer_idx = -1; return true; }
  uint16_t v = 1;
  for (int i = 0; i < s_count; i++) {
    int idx = s_order[i];
    if (v == row) { out->kind = ML_ROW_TIMER_PRIMARY; out->timer_idx = idx; return true; }
    v++;
    if (ml_timer_shows_detail(idx, selected_idx)) {
      if (v == row) { out->kind = ML_ROW_TIMER_DETAIL; out->timer_idx = idx; return true; }
      v++;
    }
  }
  return false;
}

static bool ml_is_item_boundary_row(uint16_t row, int selected_idx) {
  MlRowInfo cur;
  MlRowInfo next;
  if (!ml_row_info_for(row, selected_idx, &cur)) { return false; }
  bool has_next = ml_row_info_for((uint16_t)(row + 1), selected_idx, &next);
  // "+ New timer" always gets a closing divider when any timer follows it;
  // the very last row in the list (whichever kind) gets one too, to cap the
  // list the same way a boundary between two different timers does.
  if (cur.kind == ML_ROW_NEW) { return has_next; }
  if (!has_next) { return true; }
  return cur.timer_idx != next.timer_idx;
}

static int ml_row_for_timer_primary(int timer_idx, int selected_idx) {
  int v = 1;
  for (int i = 0; i < s_count; i++) {
    int idx = s_order[i];
    if (idx == timer_idx) { return v; }
    v++;
    if (ml_timer_shows_detail(idx, selected_idx)) { v++; }
  }
  return -1;
}

static int ml_order_pos_for_timer(int timer_idx) {
  for (int i = 0; i < s_count; i++) {
    if (s_order[i] == timer_idx) { return i; }
  }
  return -1;
}

static int ml_row_for_new(int selected_idx) {
  (void)selected_idx;
  return 0;
}

static int ml_row_top_for(uint16_t row, int selected_idx) {
  int y = 0;
  for (uint16_t r = 0; r < row; r++) {
    MlRowInfo ri;
    if (!ml_row_info_for(r, selected_idx, &ri)) { break; }
    y += ml_row_height_for_kind(ri.kind);
  }
  return y;
}

static bool ml_block_for_selection(int selected_idx, int *out_y, int *out_h) {
  if (selected_idx == -1) {
    int row = ml_row_for_new(selected_idx);
    if (row < 0) { return false; }
    if (out_y) { *out_y = ml_row_top_for((uint16_t)row, selected_idx); }
    if (out_h) { *out_h = ML_ROW_H_PRIMARY; }
    return true;
  }
  int row = ml_row_for_timer_primary(selected_idx, selected_idx);
  if (row < 0) { return false; }
  int h = ML_ROW_H_PRIMARY;
  if (ml_timer_shows_detail(selected_idx, selected_idx)) { h += ML_ROW_H_DETAIL; }
  if (out_y) { *out_y = ml_row_top_for((uint16_t)row, selected_idx); }
  if (out_h) { *out_h = h; }
  return true;
}

static bool ml_current_highlight_rect(int *out_y, int *out_h) {
  return ml_block_for_selection(s_menu_selected_timer_idx, out_y, out_h);
}

static void ml_stop_animation(void) {
  // Selection highlight movement is intentionally immediate (no interpolation).
}

static void ml_scroll_item_bounds_into_view(int item_y, int item_h) {
  if (!s_menu) { return; }
  ScrollLayer *sl = menu_layer_get_scroll_layer(s_menu);
  if (!sl) { return; }
  GPoint off = scroll_layer_get_content_offset(sl);
  GRect vb = layer_get_bounds(menu_layer_get_layer(s_menu));
  int vis_top = -off.y;
  int vis_bottom = vis_top + vb.size.h - 1;
  int item_bottom = item_y + item_h;
  int target_top = vis_top;
  if (item_y < vis_top) { target_top = item_y; }
  else if (item_bottom > vis_bottom) { target_top = item_bottom - vb.size.h - 1; }
  else { return; }
  GSize cs = scroll_layer_get_content_size(sl);
  int max_top = cs.h - vb.size.h;
  if (max_top < 0) { max_top = 0; }
  if (target_top < 0) { target_top = 0; }
  if (target_top > max_top) { target_top = max_top; }
  if (target_top == vis_top) { return; }
  scroll_layer_set_content_offset(sl, GPoint(0, -target_top), false);
}

static void ml_row_colors(const Timer *t, bool selected, int64_t now, GColor *bg, GColor *fg) {
  bool overtime = tc_is_overtime(t, now);
  if (selected) {
    *fg = GColorWhite;
    if (overtime) { *bg = PBL_IF_COLOR_ELSE(GColorDarkCandyAppleRed, GColorBlack); }
    else switch (t->state) {
      case TS_RUNNING: *bg = PBL_IF_COLOR_ELSE(GColorDarkGreen, GColorBlack); break;
      case TS_PAUSED:  *bg = PBL_IF_COLOR_ELSE(GColorArmyGreen, GColorBlack); break;
      default:         *bg = GColorBlack; break;   // TS_IDLE
    }
  } else {
    *fg = GColorBlack;
    if (overtime) { *bg = PBL_IF_COLOR_ELSE(GColorSunsetOrange, GColorWhite); }
    else switch (t->state) {
      case TS_RUNNING: *bg = PBL_IF_COLOR_ELSE(GColorMediumSpringGreen, GColorWhite); break;
      case TS_PAUSED:  *bg = PBL_IF_COLOR_ELSE(GColorYellow, GColorWhite); break;
      default:         *bg = GColorWhite; break;   // TS_IDLE
    }
  }
}

static void ml_draw_state_icon(GContext *gctx, int x, int y, TimerState st, GColor color) {
  graphics_context_set_fill_color(gctx, color);
  if (st == TS_PAUSED) {
    graphics_fill_rect(gctx, GRect(x, y, 3, 12), 0, GCornerNone);
    graphics_fill_rect(gctx, GRect(x + 5, y, 3, 12), 0, GCornerNone);
    return;
  }
  if (st == TS_RUNNING) {
    const int h = 12;
    const int w = 10;
    for (int row = 0; row < h; row++) {
      int d = (row <= (h / 2)) ? ((h / 2) - row) : (row - (h / 2));
      int span = w - (d * w) / (h / 2 + 1);
      if (span < 1) { span = 1; }
      graphics_fill_rect(gctx, GRect(x, y + row, span, 1), 0, GCornerNone);
    }
    return;
  }
  // Stopped: simple square.
  graphics_fill_rect(gctx, GRect(x, y + 1, 10, 10), 0, GCornerNone);
}

// Arrow-shaped progress bar: a rectangular "shaft" plus a triangular "head",
// like a play-icon's cousin. `frac` (0..1) fills the shape left-to-right —
// the shaft fills solid first, then the head's tip fills in as frac nears 1.
// Drawn as scanlines (same technique as the running-state icon above) rather
// than a generic polygon-clip, since the shape only has two straight tapers.
static void ml_draw_arrow_progress(GContext *gctx, GRect box, float frac, GColor outline, GColor fill) {
  if (frac < 0.f) { frac = 0.f; }
  if (frac > 1.f) { frac = 1.f; }
  int w = box.size.w, h = box.size.h;
  int head_w = (w >= 20) ? 8 : 6;
  if (head_w > w) { head_w = w; }
  int shaft_w = w - head_w;
  int half_h = h / 2;
  int fill_x = (int)(frac * w + 0.5f);

  graphics_context_set_fill_color(gctx, fill);
  for (int row = 0; row < h; row++) {
    int d = (row <= half_h) ? (half_h - row) : (row - half_h);
    int edge = shaft_w + (half_h > 0 ? (head_w * (half_h - d)) / half_h : 0);
    int seg = fill_x < edge ? fill_x : edge;
    if (seg > 0) {
      graphics_fill_rect(gctx, GRect(box.origin.x, box.origin.y + row, seg, 1), 0, GCornerNone);
    }
  }

  graphics_context_set_stroke_color(gctx, outline);
  graphics_draw_line(gctx, GPoint(box.origin.x, box.origin.y),
                            GPoint(box.origin.x + shaft_w, box.origin.y));
  graphics_draw_line(gctx, GPoint(box.origin.x, box.origin.y + h - 1),
                            GPoint(box.origin.x + shaft_w, box.origin.y + h - 1));
  graphics_draw_line(gctx, GPoint(box.origin.x, box.origin.y),
                            GPoint(box.origin.x, box.origin.y + h - 1));
  graphics_draw_line(gctx, GPoint(box.origin.x + shaft_w, box.origin.y),
                            GPoint(box.origin.x + w - 1, box.origin.y + half_h));
  graphics_draw_line(gctx, GPoint(box.origin.x + shaft_w, box.origin.y + h - 1),
                            GPoint(box.origin.x + w - 1, box.origin.y + half_h));
}

static uint16_t ml_num_rows(MenuLayer *ml, uint16_t section, void *ctx) {
  uint16_t rows = (uint16_t)(s_count + 1); // leading "New timer" + primary rows
  for (int i = 0; i < s_count; i++) {
    if (ml_timer_shows_detail(s_order[i], s_menu_selected_timer_idx)) { rows++; }
  }
  return rows;
}

static int16_t ml_cell_height(MenuLayer *ml, MenuIndex *ci, void *ctx) {
  MlRowInfo info;
  if (!ml_row_info_for(ci->row, s_menu_selected_timer_idx, &info)) { return ML_ROW_H_PRIMARY; }
  return ml_row_height_for_kind(info.kind);
}

// Detail sub-row content: value (remaining, or duration once stopped) plus
// the arrow-shaped progress bar and elapsed time while running/paused (or
// a plain "remaining" suffix once idle) - shared verbatim between the main
// list's own selected/expanded row (ML_ROW_TIMER_DETAIL, called from
// ml_draw_row below). `b` is the
// sub-row's own box - all drawing is relative to its origin, so it can be
// positioned anywhere (a menu cell is always at (0,0)).
static void ml_draw_detail_line(GContext *gctx, GRect b, const Timer *t, GColor fg) {
  graphics_context_set_text_color(gctx, fg);
  bool small = (b.size.w <= 144);
  bool running = (t->state == TS_RUNNING);
  bool paused = (t->state == TS_PAUSED);
  bool stopped = (t->state != TS_RUNNING && t->state != TS_PAUSED);
  GFont f_value = fonts_get_system_font(
    small
      ? ((running || paused) ? FONT_KEY_GOTHIC_18_BOLD : FONT_KEY_GOTHIC_18)
      : ((running || paused) ? FONT_KEY_GOTHIC_24_BOLD : FONT_KEY_GOTHIC_24)
  );
  GFont f_suffix = fonts_get_system_font(small ? FONT_KEY_GOTHIC_18 : FONT_KEY_GOTHIC_24);
  int th = small ? 22 : 28;
  int ty = (b.size.h - th) / 2 - 5;
  int idx = (int)(t - s_timers);
  char rem[24];
  int32_t detail_secs;
  int64_t overtime_ms = 0;
  bool overtime = overtime_ms_shown(idx, &overtime_ms);
  if (overtime) {
    // Whole seconds (this text and the elapsed time) flip with the hundredths.
    detail_secs = -(int32_t)(overtime_ms / 1000);
  } else if (!remaining_override_get(idx, &detail_secs)) {
    detail_secs = stopped ? t->duration : tc_remaining_now(t, now_s());
  }
  if (remaining_override_invalid(idx)) {
    snprintf(rem, sizeof(rem), "BAD");
  } else if (overtime && overtime_format_cs(rem, sizeof(rem), idx, overtime_ms, OVERTIME_CS_LIST_ACTIVE_S)) {
    // rem is filled in
  } else {
    tc_format_fixed(rem, sizeof(rem), detail_secs);
  }
  bool hide_seconds = timer_seconds_hidden(t);
  if (hide_seconds) { mask_seconds(rem); }
  char value_display[40];
  snprintf(value_display, sizeof(value_display), "%s", rem);
  if (!running && launch_sync_applies_for_timer(t)) {
    char sync[16];
    format_launch_sync_suffix(sync, sizeof(sync));
    size_t len = strlen(value_display);
    if (len + 1 < sizeof(value_display)) {
      value_display[len++] = ' ';
      value_display[len] = '\0';
    }
    strncat(value_display, sync, sizeof(value_display) - strlen(value_display) - 1);
  }
  graphics_draw_text(gctx, value_display, f_value, GRect(b.origin.x + 4, b.origin.y + ty, b.size.w - 8, th),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  GSize vw = graphics_text_layout_get_content_size(value_display, f_value,
    GRect(0, 0, b.size.w, th), GTextOverflowModeFill, GTextAlignmentLeft);
  int suffix_x = 4 + vw.w + 4;
  if (running || paused) {
    // "<remaining> -> <elapsed>": the arrow is a progress bar, filling
    // left-to-right as elapsed grows toward the configured duration (fully
    // filled once in overtime, since elapsed then exceeds duration). Shown
    // for paused timers too, frozen at their remaining/elapsed at pause.
    int32_t elapsed = t->duration - detail_secs;
    float frac = (t->duration > 0) ? ((float)elapsed / (float)t->duration) : 1.f;
    char elapsed_str[24];
    tc_format_fixed(elapsed_str, sizeof(elapsed_str), elapsed);
    if (hide_seconds) { mask_seconds(elapsed_str); }
    GSize ew = graphics_text_layout_get_content_size(elapsed_str, f_value,
      GRect(0, 0, b.size.w, th), GTextOverflowModeFill, GTextAlignmentLeft);
    int arrow_h = small ? 10 : 12;
    int arrow_y = ty + (th - arrow_h) / 2 + 1 + 2;
    // Elapsed time anchors to the screen's right edge; the arrow stretches
    // to fill whatever's left between the remaining-time text and it.
    int elapsed_x = b.size.w - 4 - ew.w;
    int arrow_x = suffix_x + 2;
    int arrow_w = elapsed_x - 6 - arrow_x;
    if (arrow_w >= 10) {
      ml_draw_arrow_progress(gctx, GRect(b.origin.x + arrow_x, b.origin.y + arrow_y, arrow_w, arrow_h), frac, fg, fg);
      graphics_context_set_text_color(gctx, fg);
      graphics_draw_text(gctx, elapsed_str, f_value, GRect(b.origin.x + elapsed_x, b.origin.y + ty, b.size.w - 4 - elapsed_x, th),
        GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    }
  } else if (suffix_x < b.size.w - 8) {
    graphics_draw_text(gctx, "remaining", f_suffix, GRect(b.origin.x + suffix_x, b.origin.y + ty, b.size.w - 4 - suffix_x, th),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  }
}

// Primary sub-row content: state icon + fixed-width HH:MM:SS time, then the
// description - shared verbatim between the main list's single-line row
// (ml_draw_row below).
// See ml_draw_detail_line's own comment for the `b`-is-a-relocatable-box
// convention.
static void ml_draw_primary_line(GContext *gctx, GRect b, const Timer *t, GColor fg) {
  graphics_context_set_text_color(gctx, fg);
  bool small = (b.size.w <= 144);
  GFont tf = fonts_get_system_font(small ? FONT_KEY_GOTHIC_18_BOLD : FONT_KEY_GOTHIC_24_BOLD);
  int th = small ? 22 : 28;
  int ty = (b.size.h - th) / 2 - 2;
  int icon_x = 4;
  int icon_y = ty + (th - 12) / 2 + 3;
  ml_draw_state_icon(gctx, b.origin.x + icon_x, b.origin.y + icon_y, t->state, fg);
  int time_x = icon_x + 16;
  bool show_full_duration = (t->state == TS_RUNNING) || (t->state == TS_PAUSED);
  int32_t primary_secs = show_full_duration ? t->duration : tc_remaining_now(t, now_s());
  char rem[16]; tc_format_fixed(rem, sizeof(rem), primary_secs);
  graphics_draw_text(gctx, rem, tf, GRect(b.origin.x + time_x, b.origin.y + ty, b.size.w - time_x - 4, th),
    GTextOverflowModeFill, GTextAlignmentLeft, NULL);
  // Start the description just after the time text (the fixed format renders a
  // constant width) with a small gap — much tighter than the old 96px column.
  GSize tw = graphics_text_layout_get_content_size(rem, tf,
    GRect(0, 0, b.size.w, th), GTextOverflowModeFill, GTextAlignmentLeft);
  int desc_x = time_x + tw.w + 4;
  if (t->name[0]) {
    graphics_draw_text(gctx, t->name, tf,
      GRect(b.origin.x + desc_x, b.origin.y + ty, b.size.w - 4 - desc_x, th),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
  }
}

static void ml_draw_row(GContext *gctx, const Layer *cell, MenuIndex *ci, void *ctx) {
  MlRowInfo info;
  if (!ml_row_info_for(ci->row, s_menu_selected_timer_idx, &info)) { return; }
  if (info.kind == ML_ROW_NEW) {
    GRect b = layer_get_bounds(cell);
    bool selected = (s_menu_selected_timer_idx == -1);
    graphics_context_set_fill_color(gctx, GColorWhite);
    graphics_fill_rect(gctx, b, 0, GCornerNone);
    int hy, hh;
    if (ml_current_highlight_rect(&hy, &hh)) {
      int row_top = ml_row_top_for(ci->row, s_menu_selected_timer_idx);
      int row_bottom = row_top + b.size.h;
      int h_top = hy;
      int h_bottom = hy + hh;
      int ov_top = (h_top > row_top) ? h_top : row_top;
      int ov_bottom = (h_bottom < row_bottom) ? h_bottom : row_bottom;
      if (ov_top < ov_bottom) {
        graphics_context_set_fill_color(gctx, GColorBlack);
        graphics_fill_rect(gctx, GRect(0, ov_top - row_top, b.size.w, ov_bottom - ov_top), 0, GCornerNone);
      }
    }
    graphics_context_set_text_color(gctx, selected ? GColorWhite : GColorBlack);
    graphics_draw_text(gctx, "+ New timer", fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
      GRect(4, (b.size.h - 26) / 2 - 3, b.size.w - 8, 26),
      GTextOverflowModeFill, GTextAlignmentCenter, NULL);
    if (ml_is_item_boundary_row(ci->row, s_menu_selected_timer_idx)) {
      graphics_context_set_stroke_color(gctx, GColorDarkGray);
      graphics_draw_line(gctx, GPoint(0, b.size.h - 1), GPoint(b.size.w - 1, b.size.h - 1));
    }
    return;
  }
  Timer *t = &s_timers[info.timer_idx];
  // Tint each row by state so running/paused/done stand out at a glance (color
  // displays only; b&w falls back to the standard white/black look). The selected
  // row uses a DARK shade of the same hue + white text so it still reads as the
  // cursor AND keeps its state colour; idle selected stays the plain black highlight.
  bool selected = (s_menu_selected_timer_idx == info.timer_idx);
  // effective_now_for(), not now_s() - the overtime/running color tint must
  // use the SAME time base as the printed remaining/elapsed text below
  // (ml_draw_detail_line, also effective_now_for()), or a display-override
  // row could show inconsistent text/color.
  int64_t now = effective_now_for(info.timer_idx, t);
  GColor bg, fg, sel_bg, unused_fg;
  ml_row_colors(t, false, now, &bg, &unused_fg);
  ml_row_colors(t, true, now, &sel_bg, &unused_fg);
  ml_row_colors(t, selected, now, &unused_fg, &fg);
  graphics_context_set_fill_color(gctx, bg);
  graphics_fill_rect(gctx, layer_get_bounds(cell), 0, GCornerNone);
  int hy, hh;
  if (ml_current_highlight_rect(&hy, &hh)) {
    int row_top = ml_row_top_for(ci->row, s_menu_selected_timer_idx);
    int row_bottom = row_top + layer_get_bounds(cell).size.h;
    int h_top = hy;
    int h_bottom = hy + hh;
    int ov_top = (h_top > row_top) ? h_top : row_top;
    int ov_bottom = (h_bottom < row_bottom) ? h_bottom : row_bottom;
    if (ov_top < ov_bottom) {
      graphics_context_set_fill_color(gctx, sel_bg);
      graphics_fill_rect(gctx, GRect(0, ov_top - row_top, layer_get_bounds(cell).size.w, ov_bottom - ov_top), 0, GCornerNone);
    }
  }
  graphics_context_set_text_color(gctx, fg);
  GRect b = layer_get_bounds(cell);
  if (info.kind == ML_ROW_TIMER_DETAIL) {
    ml_draw_detail_line(gctx, b, t, fg);
    if (ml_is_item_boundary_row(ci->row, s_menu_selected_timer_idx)) {
      graphics_context_set_stroke_color(gctx, GColorDarkGray);
      graphics_draw_line(gctx, GPoint(0, b.size.h - 1), GPoint(b.size.w - 1, b.size.h - 1));
    }
    return;
  }
  // Single line: fixed-width HH:MM:SS time first (bold) so the column aligns and is
  // easy to compare, then the description. State is conveyed by the row tint.
  ml_draw_primary_line(gctx, b, t, fg);
  if (ml_is_item_boundary_row(ci->row, s_menu_selected_timer_idx)) {
    graphics_context_set_stroke_color(gctx, GColorDarkGray);
    graphics_draw_line(gctx, GPoint(0, b.size.h - 1), GPoint(b.size.w - 1, b.size.h - 1));
  }
}

static void confirm_timer_cb(void *data) {
  s_confirm_timer = NULL;
  close_to_watchface();   // -> watchface (with exit reason)
}

static void confirm_update_proc(Layer *layer, GContext *gctx) {
  GRect b = layer_get_bounds(layer);
  int cx = b.size.w / 2;
  int cy = b.size.h / 2;
  // white foreground on the saturated-green window (black on the b&w fallback),
  // mirroring the alarm screen's white-on-red look
  GColor fg = PBL_IF_COLOR_ELSE(GColorWhite, GColorBlack);
  // checkmark (two thick strokes)
  graphics_context_set_stroke_color(gctx, fg);
  graphics_context_set_stroke_width(gctx, 6);
  graphics_draw_line(gctx, GPoint(cx - 24, cy - 42), GPoint(cx - 8, cy - 26));
  graphics_draw_line(gctx, GPoint(cx - 8, cy - 26), GPoint(cx + 26, cy - 60));
  graphics_context_set_text_color(gctx, fg);
  // name (or the time, if unnamed) — large
  graphics_draw_text(gctx, s_confirm_name, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD),
    GRect(2, cy - 18, b.size.w - 4, 36), GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  if (s_confirm_named) {
    // duration (only when named, to avoid showing the time twice) — large + bold
    graphics_draw_text(gctx, s_confirm_time, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD),
      GRect(2, cy + 20, b.size.w - 4, 34), GTextOverflowModeFill, GTextAlignmentCenter, NULL);
    graphics_draw_text(gctx, "Started", fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
      GRect(2, cy + 56, b.size.w - 4, 30), GTextOverflowModeFill, GTextAlignmentCenter, NULL);
  } else {
    graphics_draw_text(gctx, "Started", fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
      GRect(2, cy + 22, b.size.w - 4, 30), GTextOverflowModeFill, GTextAlignmentCenter, NULL);
  }
}

static void confirm_window_load(Window *w) {
  Layer *root = window_get_root_layer(w);
  s_confirm_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_confirm_layer, confirm_update_proc);
  layer_add_child(root, s_confirm_layer);
}

static void confirm_window_unload(Window *w) {
  if (s_confirm_timer) { app_timer_cancel(s_confirm_timer); s_confirm_timer = NULL; }
  if (s_confirm_layer) { layer_destroy(s_confirm_layer); s_confirm_layer = NULL; }
}

// Flash a "Started" screen for ~1.1s, then pop the whole stack (-> watchface).
// Only called on a start action when AutoReturnStart is on.
static void show_start_confirmation(int idx) {
  Timer *t = &s_timers[idx];
  if (remaining_override_invalid(idx)) {
    snprintf(s_confirm_time, sizeof(s_confirm_time), "BAD");
  } else {
    tc_format_remaining(s_confirm_time, sizeof(s_confirm_time), tc_remaining_now(t, effective_now_for(idx, t)));
  }
  s_confirm_named = (t->name[0] != 0);
  if (s_confirm_named) {
    strncpy(s_confirm_name, t->name, sizeof(s_confirm_name));
  } else {
    strncpy(s_confirm_name, s_confirm_time, sizeof(s_confirm_name));
  }
  s_confirm_name[sizeof(s_confirm_name) - 1] = 0;
  if (!s_confirm_window) {
    s_confirm_window = window_create();
    window_set_background_color(s_confirm_window, PBL_IF_COLOR_ELSE(GColorIslamicGreen, GColorWhite));
    window_set_window_handlers(s_confirm_window,
      (WindowHandlers){ .load = confirm_window_load, .unload = confirm_window_unload });
  }
  window_stack_push(s_confirm_window, true);
  s_confirm_timer = app_timer_register(1100, confirm_timer_cb, NULL);
}

static bool ml_resolve_selected_target(uint16_t row, int *out_idx, bool *out_new_row) {
  MlRowInfo info;
  if (!ml_row_info_for(row, s_menu_selected_timer_idx, &info)) { return false; }
  if (info.kind == ML_ROW_NEW) {
    if (out_new_row) { *out_new_row = true; }
    if (out_idx) { *out_idx = -1; }
    return true;
  }
  if (out_new_row) { *out_new_row = false; }
  if (out_idx) { *out_idx = info.timer_idx; }
  return true;
}

static void ml_select(MenuLayer *ml, MenuIndex *ci, void *ctx) {
  idle_reset();
  int idx = -1;
  bool is_new = false;
  if (!ml_resolve_selected_target(ci->row, &idx, &is_new)) { return; }
  if (is_new) { create_new_timer(); return; }
  // An unstarted (idle) timer has only one useful action — skip the menu,
  // just start it from full duration. A finished (overtime) timer is still
  // TS_RUNNING (see tc_is_overtime), so it opens the same run control menu
  // as any other RUNNING timer (Stop/Pause/+1/-1, no Delete) instead of
  // restarting blind.
  Timer *sel_t = &s_timers[idx];
  if (sel_t->state == TS_IDLE) {
    int32_t base = sel_t->remaining;
    if (base < 1) { base = sel_t->duration; }
    start_with_secs(sel_t, launch_adjust_start_secs(base));
    ensure_unnamed_star(idx);
    StartTailResult str = finish_start_tail(idx);
    if (str == START_FIRED) { return; }
    select_timer_row(idx);
    if (start_returns_to_watchface(idx)) { show_start_confirmation(idx); }   // flash, then pop to watchface
    return;
  } else {
    open_detail_window(idx, DSTYLE_LEGACY);
  }
}

// Long SELECT opens the timer edit menu for any existing row.
static void ml_select_long(MenuLayer *ml, MenuIndex *ci, void *ctx) {
  idle_reset();
  int idx = -1;
  bool is_new = false;
  if (!ml_resolve_selected_target(ci->row, &idx, &is_new) || is_new) { return; }
  open_detail_window(idx, DSTYLE_LONG_EXISTING);
}

static void ml_selection_changed(MenuLayer *ml, MenuIndex new_i, MenuIndex old_i, void *ctx) {
  (void)old_i;
  if (s_menu_internal_selection) { return; }
  idle_reset();  // user-driven UP/DOWN scroll - same as detail_up_click/detail_down_click
  MlRowInfo new_info;
  if (!ml_row_info_for(new_i.row, s_menu_selected_timer_idx, &new_info)) { return; }

  int16_t prev_selected = s_menu_selected_timer_idx;

  int16_t next_selected = -1;
  bool moving_down = (new_i.row > old_i.row);
  bool moving_up = (new_i.row < old_i.row);

  if (new_info.kind == ML_ROW_NEW) {
    next_selected = -1;
  } else if (new_info.kind == ML_ROW_TIMER_DETAIL && new_info.timer_idx == prev_selected) {
    // Skip selecting the detail row itself: jump to adjacent logical item.
    int pos = ml_order_pos_for_timer(prev_selected);
    if (moving_down) {
      if (pos >= 0 && pos + 1 < s_count) { next_selected = (int16_t)s_order[pos + 1]; }
      else { next_selected = (int16_t)prev_selected; }
    } else if (moving_up) {
      if (pos > 0) { next_selected = (int16_t)s_order[pos - 1]; }
      else { next_selected = (int16_t)prev_selected; }
    } else {
      next_selected = (int16_t)new_info.timer_idx;
    }
  } else {
    next_selected = (int16_t)new_info.timer_idx;
  }

  s_menu_selected_timer_idx = next_selected;
  int target_row = (next_selected == -1)
    ? ml_row_for_new(next_selected)
    : ml_row_for_timer_primary(next_selected, next_selected);
  bool logical_changed = (next_selected != prev_selected);
  bool cursor_needs_reanchor = (target_row >= 0 && (int)new_i.row != target_row);
  if (!logical_changed && !cursor_needs_reanchor) {
    if (s_empty_hint_layer) { layer_mark_dirty(s_empty_hint_layer); }
    return;
  }
  if (s_menu) {
    s_menu_internal_selection = true;
    int to_y = 0, to_h = 0;
    if (target_row >= 0) { ml_block_for_selection(next_selected, &to_y, &to_h); }
    if (target_row >= 0) {
      menu_layer_set_selected_index(s_menu, (MenuIndex){ .section = 0, .row = (uint16_t)target_row }, MenuRowAlignNone, false);
    }
    s_menu_internal_selection = false;
    if (target_row >= 0 && ml_block_for_selection(next_selected, &to_y, &to_h)) {
      s_menu_visual_y = (int16_t)to_y;
      s_menu_visual_h = (int16_t)to_h;
      s_menu_visual_valid = true;
      ml_reload_data();
      ml_scroll_item_bounds_into_view(to_y, to_h);
    } else {
      ml_reload_data();
    }
  }
  if (s_empty_hint_layer) { layer_mark_dirty(s_empty_hint_layer); }
}

// ---- AppMessage inbox: a TimerConfig string + SortOrder int -> reconcile ----
static void inbox_received(DictionaryIterator *iter, void *ctx) {
  Tuple *sort = dict_find(iter, MESSAGE_KEY_SortOrder);
  if (sort) {
    int m = (int)sort->value->int32;
    if (m < SORT_MRU || m > SORT_LONGEST) { m = SORT_MRU; }
    s_sort = (SortMode)m;
    store_save_sort(s_sort);
  }
  Tuple *autoret_start = dict_find(iter, MESSAGE_KEY_AutoReturnStart);
  if (autoret_start) {
    s_auto_return_start = autoret_start->value->int32 != 0;
    store_save_autoreturn_start(s_auto_return_start);
  }
  Tuple *autoret_stop = dict_find(iter, MESSAGE_KEY_AutoReturnStop);
  if (autoret_stop) {
    s_auto_return_stop = autoret_stop->value->int32 != 0;
    store_save_autoreturn_stop(s_auto_return_stop);
  }
  Tuple *runfirst = dict_find(iter, MESSAGE_KEY_RunningFirst);
  if (runfirst) {
    s_running_first = runfirst->value->int32 != 0;
    store_save_runningfirst(s_running_first);
  }
  Tuple *deffin = dict_find(iter, MESSAGE_KEY_DefaultFinishAction);
  if (deffin) {
    s_default_finish_delete = deffin->value->int32 != 0;
    store_save_default_finish_delete(s_default_finish_delete);
  }
  Tuple *runoncreate = dict_find(iter, MESSAGE_KEY_RunOnCreate);
  if (runoncreate) {
    s_run_on_create = runoncreate->value->int32 != 0;
    store_save_runoncreate(s_run_on_create);
  }
  Tuple *kbnew = dict_find(iter, MESSAGE_KEY_KeyboardOnNewTimer);
  if (kbnew) {
    s_keyboard_on_new_timer = kbnew->value->int32 != 0;
    store_save_keyboard_new_timer(s_keyboard_on_new_timer);
  }
  Tuple *kbtouch = dict_find(iter, MESSAGE_KEY_KeyboardOnMainTouch);
  if (kbtouch) {
    s_keyboard_on_main_touch = kbtouch->value->int32 != 0;
    store_save_keyboard_main_touch(s_keyboard_on_main_touch);
  }
  Tuple *idle = dict_find(iter, MESSAGE_KEY_IdleExitSec);
  int isec = idle_read_seconds(idle);
  if (isec >= 0) {
    s_idle_timeout_sec = isec;
    store_save_idleexit(isec);
    idle_reset();
  }
  Tuple *otopen = dict_find(iter, MESSAGE_KEY_OvertimeStayOpen);
  if (otopen) {
    s_overtime_stay_open = otopen->value->int32 != 0;
    store_save_overtime_stay_open(s_overtime_stay_open);
  }
  Tuple *saver = dict_find(iter, MESSAGE_KEY_BatterySaverSec);
  if (saver) {
    s_battery_saver_sec = saver->value->int32;
    store_save_battery_saver(s_battery_saver_sec);
  }
  Tuple *ls = dict_find(iter, MESSAGE_KEY_LaunchSync);
  if (ls) {
    s_launch_sync = ls->value->int32 != 0;
    store_save_launchsync(s_launch_sync);
    ensure_ticking();
  }
  Tuple *vibe = dict_find(iter, MESSAGE_KEY_VibePattern);
  if (vibe) {
    s_vibe_pattern = (int)vibe->value->int32;
    store_save_vibe_pattern(s_vibe_pattern);
  }
  Tuple *vol = dict_find(iter, MESSAGE_KEY_AudioVolume);
  if (vol) {
    s_audio_volume = (int)vol->value->int32;
    store_save_audio_volume(s_audio_volume);
  }
  Tuple *defvibe = dict_find(iter, MESSAGE_KEY_DefaultVibrationEnabled);
  if (defvibe) {
    s_default_vibration_enabled = defvibe->value->int32 != 0;
    store_save_default_vibration_enabled(s_default_vibration_enabled);
  }
  Tuple *defsound = dict_find(iter, MESSAGE_KEY_DefaultSoundEnabled);
  if (defsound) {
    s_default_sound_enabled = defsound->value->int32 != 0;
    store_save_default_sound_enabled(s_default_sound_enabled);
  }
  // Pause the idle auto-exit while the phone config page is open (no watch buttons are
  // pressed during config, so the idle timer would otherwise fire and kill the app —
  // and PKJS with it — closing the config page and losing unsaved changes).
  Tuple *co = dict_find(iter, MESSAGE_KEY_CfgOpen);
  if (co) {
    s_config_open = co->value->int32 ? true : false;
    if (s_config_open) { idle_cancel(); APP_LOG(APP_LOG_LEVEL_INFO, "config open: idle paused"); }
    else               { idle_reset();  APP_LOG(APP_LOG_LEVEL_INFO, "config closed: idle resumed"); }
  }
  Tuple *cfg = dict_find(iter, MESSAGE_KEY_TimerConfig);
  if (cfg && cfg->type == TUPLE_CSTRING) {
    // static, NOT on the stack: Timer[MAX_TIMERS] arrays are ~1 KB each and would
    // overflow the Pebble app stack. The inbox handler runs on the single event
    // loop, so static is safe.
    static Timer parsed[MAX_TIMERS];
    static Timer merged[MAX_TIMERS];
    static int src_index[MAX_TIMERS];
    static bool consumed[MAX_TIMERS];
    static bool dof_new[MAX_TIMERS];
    static bool vibe_new[MAX_TIMERS];
    static bool sound_new[MAX_TIMERS];
    static bool draft_new[MAX_TIMERS];
    static int8_t st_new[MAX_TIMERS];
    int cn = s_count;
    int pn = tc_parse_config(cfg->value->cstring, parsed, MAX_TIMERS);

    // tc_reconcile now matches by persistent id, so an in-place edit (same id,
    // changed name/duration) is applied to the right running timer instead of
    // being mistaken for a delete+new pair.
    int mn = tc_reconcile(s_timers, cn, parsed, pn, merged, src_index);

    memset(dof_new, 0, sizeof(dof_new));
    memset(draft_new, 0, sizeof(draft_new));
    for (int i = 0; i < MAX_TIMERS; i++) { st_new[i] = -1; }
    memset(consumed, 0, sizeof(consumed));
    for (int i = 0; i < mn; i++) {
      int src = src_index[i];
      if (src < 0) {
        // A brand-new row (no matching id in current state, e.g. added via
        // phone Clay) starts out from the configured defaults for new timers.
        vibe_new[i] = s_default_vibration_enabled;
        sound_new[i] = s_default_sound_enabled;
        continue;
      }
      dof_new[i] = s_delete_on_finish[src];
      vibe_new[i] = s_vibration_enabled[src];
      sound_new[i] = s_sound_enabled[src];
      draft_new[i] = (src == s_new_timer_idx);
      st_new[i] = s_unnamed_star[src];
      consumed[src] = true;
    }

    // Re-append a genuinely orphaned "keep" timer (a non-custom, i.e. previously
    // phone-synced, row whose id no longer appears in the phone's config - a real
    // delete, not an edit or a not-yet-absorbed watch-local timer, both of which
    // tc_reconcile already carried into merged[] above) as watch-local, flipped to
    // "After finished: Delete". If one's already stopped, there's no future
    // finish/stop to catch it - drop it outright instead of re-listing it.
    int out_n = mn;
    for (int i = 0; i < cn && out_n < MAX_TIMERS; i++) {
      if (consumed[i]) { continue; }
      if (s_delete_on_finish[i] || s_timers[i].state == TS_IDLE || tc_is_overtime(&s_timers[i], now_s())) {
        continue;
      }
      merged[out_n] = s_timers[i];
      merged[out_n].custom = true;
      dof_new[out_n] = true;
      vibe_new[out_n] = s_vibration_enabled[i];
      sound_new[out_n] = s_sound_enabled[i];
      st_new[out_n] = s_unnamed_star[i];
      out_n++;
    }

    memcpy(s_timers, merged, sizeof(Timer) * (size_t)out_n);
    s_count = out_n;
    memcpy(s_delete_on_finish, dof_new, sizeof(dof_new));
    memcpy(s_vibration_enabled, vibe_new, sizeof(vibe_new));
    memcpy(s_sound_enabled, sound_new, sizeof(sound_new));
    memcpy(s_unnamed_star, st_new, sizeof(st_new));
    for (int i = 0; i < s_count; i++) { ensure_unnamed_star(i); }
    // Rebuild draft-tracking after reconcile index remaps so BACK still discards
    // the unsaved draft timer instead of persisting it.
    s_new_timer_idx = -1;
    for (int i = 0; i < s_count; i++) {
      if (draft_new[i]) { s_new_timer_idx = i; break; }
    }
    sweep_expiries();   // catch stale expiries (overtime); no alarm for a config reconcile
    persist_all();
    rearm_wakeup();
    ensure_ticking();
    // reload_ui() below only refreshes the main list - if the per-timer edit menu
    // is open (e.g. showing "After finished") its label was just built from
    // s_delete_on_finish and won't repaint on its own otherwise.
    if (s_detail_menu && s_detail_window && window_stack_contains_window(s_detail_window)) {
      menu_layer_reload_data(s_detail_menu);
    }
  }
#ifdef APP_TEST_HOOKS
  // Testing/screenshot helper: force a timer's state and/or remaining time
  // directly by index, bypassing the normal start/pause/reset UI flow, so a
  // screenshot/test script can reach an exact state (e.g. "paused with 0:45
  // left") without simulating button presses. Not used by the phone app.
  int64_t now = now_s();
  Tuple *sti = dict_find(iter, MESSAGE_KEY_TestSetTimerIndex);
  if (sti) {
    int idx = (int)sti->value->int32;
    if (idx >= 0 && idx < s_count) {
      Timer *t = &s_timers[idx];
      Tuple *state_t = dict_find(iter, MESSAGE_KEY_TestSetTimerState);
      Tuple *rem_t = dict_find(iter, MESSAGE_KEY_TestSetTimerRemaining);
      // TestSetTimerIndex doubles as the target-index field for the
      // TestSetTimerRemainingDisplay family below (sent in the SAME
      // message) - only run the actual state/remaining backdoor mutation
      // (and its rearm_wakeup() side effects) when
      // this message really intends one, i.e. TestSetTimerState or
      // TestSetTimerRemaining is also present. Without this guard, a
      // display-override-only message (TestSetTimerIndex +
      // TestSetTimerRemainingDisplay, no state/remaining fields) would
      // re-trigger a fresh rearm_wakeup() on every single display update.
      if (state_t || rem_t) {
        // TimerState values: 0=idle/stopped, 1=running, 2=paused (see timer_calc.h).
        TimerState want = state_t ? (TimerState)state_t->value->int32 : t->state;
        int32_t secs = rem_t ? rem_t->value->int32
          : (t->state == TS_RUNNING ? (int32_t)(t->end_time - now) : t->remaining);
        t->last_used = now;
        if (want == TS_RUNNING) {
          t->state = TS_RUNNING;
          t->frac_ms = 0;
          t->end_time = now + secs;   // secs may be negative: starts already in overtime
          t->alarm_pending = false;
          t->alarm_notified = false;
        } else if (want == TS_PAUSED) {
          t->state = TS_PAUSED;
          t->frac_ms = 0;
          t->remaining = secs;
        } else {
          t->state = TS_IDLE;
          t->frac_ms = 0;
          // Matches tc_reset(): a real Stop always snaps back to the full
          // configured duration - "idle with time left off the full
          // duration" isn't a state a real user can ever reach. Without an
          // explicit TestSetTimerRemaining, reset to the full duration
          // instead of falling back to a live-elapsed snapshot (secs, used
          // by the TS_PAUSED branch above) - that fallback let this
          // backdoor land a timer in a screen state impossible in actual
          // app usage, which showed up as an idle row in a golden
          // drifting by a real elapsed second between runs. An explicit
          // TestSetTimerRemaining is still honored exactly as before.
          t->remaining = rem_t ? (secs < 0 ? 0 : secs) : t->duration;
          t->end_time = 0;
          t->alarm_pending = false;
          t->alarm_notified = false;
        }
        sweep_expiries();   // catch an immediate overtime (e.g. remaining set to 0 while running)
        persist_all();
        rearm_wakeup();
        ensure_ticking();
      }
    }
  }
  // Testing/screenshot helper: an explicit, per-timer remaining/overtime
  // display override, targeted via the same TestSetTimerIndex field as
  // above (sent in the SAME message). Checked against the real
  // tc_remaining_now() at set-time when a tolerance is given - see
  // effective_now_for()/remaining_override_invalid() and the design
  // comment above s_test_remaining_override_set.
  Tuple *disp_t = dict_find(iter, MESSAGE_KEY_TestSetTimerRemainingDisplay);
  if (sti && disp_t) {
    int idx = (int)sti->value->int32;
    if (idx >= 0 && idx < s_count) {
      int32_t requested = disp_t->value->int32;
      s_test_remaining_override_set[idx] = true;
      s_test_remaining_override_secs[idx] = requested;
      Tuple *tol_t = dict_find(iter, MESSAGE_KEY_TestSetTimerRemainingDisplayToleranceSec);
      if (tol_t) {
        int64_t truth = tc_remaining_now(&s_timers[idx], now_s());
        int64_t diff = requested - truth;
        if (diff < 0) { diff = -diff; }
        s_test_remaining_override_invalid[idx] = diff > tol_t->value->int32;
      } else {
        s_test_remaining_override_invalid[idx] = false;  // no tolerance given = no check
      }
    }
  }
  // Testing/screenshot helper: an explicit clock-of-day display override
  // ("HH:MM"), checked against the real system clock at set-time when a
  // tolerance (in minutes) is given.
  Tuple *clock_disp_t = dict_find(iter, MESSAGE_KEY_TestSetClockDisplay);
  if (clock_disp_t) {
    snprintf(s_test_clock_override_str, sizeof(s_test_clock_override_str), "%s", clock_disp_t->value->cstring);
    s_test_clock_override_set = true;
    Tuple *tol_t = dict_find(iter, MESSAGE_KEY_TestSetClockDisplayToleranceMinutes);
    if (tol_t) {
      int req_h = 0, req_m = 0;
      test_parse_hhmm(clock_disp_t->value->cstring, &req_h, &req_m);
      int req_total = req_h * 60 + req_m;
      time_t rt = time(NULL);
      struct tm *lt = localtime(&rt);
      int real_total = lt->tm_hour * 60 + lt->tm_min;
      int diff = req_total - real_total;
      if (diff < 0) { diff = -diff; }
      if (diff > 720) { diff = 1440 - diff; }  // wrap at midnight
      s_test_clock_override_invalid = diff > tol_t->value->int32;
    } else {
      s_test_clock_override_invalid = false;
    }
  }
  // Testing/screenshot helper: an explicit elapsed-since-launch display
  // override, checked against the real raw_launch_elapsed_s() at set-time
  // when a tolerance is given.
  Tuple *elapsed_disp_t = dict_find(iter, MESSAGE_KEY_TestSetLaunchElapsedDisplaySec);
  if (elapsed_disp_t) {
    s_test_launch_elapsed_override_set = true;
    s_test_launch_elapsed_override_secs = elapsed_disp_t->value->int32;
    Tuple *tol_t = dict_find(iter, MESSAGE_KEY_TestSetLaunchElapsedDisplayToleranceSec);
    if (tol_t) {
      int64_t truth = raw_launch_elapsed_s();
      int64_t diff = s_test_launch_elapsed_override_secs - truth;
      if (diff < 0) { diff = -diff; }
      s_test_launch_elapsed_override_invalid = diff > tol_t->value->int32;
    } else {
      s_test_launch_elapsed_override_invalid = false;
    }
  }
#endif
  reload_ui();
  tick_soon();   // timers or the battery saver setting may have changed
}

// Outbox result handlers. These MUST be registered before sending: on hardware
// the phone ACKs our outbound Request and the SDK invokes the result callback —
// if it's NULL the app jumps to a null address and faults (the emulator never
// hits this because there's no phone to ACK).
static void outbox_sent(DictionaryIterator *iter, void *ctx) {}
static void outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *ctx) {
  APP_LOG(APP_LOG_LEVEL_WARNING, "outbox failed: %d", (int)reason);
}

// Ask the phone for the current config. A watchapp only receives AppMessages
// while running, so config saved on the phone while this app was closed never
// arrived; on launch we request it and the phone replies (see config_sync.ts).
static void request_config(void) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) == APP_MSG_OK) {
    dict_write_uint8(out, MESSAGE_KEY_Request, 1);
    app_message_outbox_send();
  }
}

// Tell the phone to save a new unnamed timer of `secs` seconds (appended to its
// TimerConfig + Clay store). The watch keeps the running timer locally (flagged
// custom) so it survives even if this send fails / the phone is offline.
static void send_add_timer(int32_t secs, const char *name, uint32_t id) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) == APP_MSG_OK) {
    dict_write_uint32(out, MESSAGE_KEY_AddTimer, (uint32_t)secs);
    if (name) { dict_write_cstring(out, MESSAGE_KEY_AddTimerName, name); }
    dict_write_uint32(out, MESSAGE_KEY_AddTimerId, id);
    app_message_outbox_send();
  }
}

// Tell the phone to drop the timer at list index `idx` from its TimerConfig +
// Clay store. Best-effort, like send_add_timer: if it fails (phone offline) the
// watch still removes it locally, but a later config reconcile will re-add it.
static void send_delete_timer(int32_t idx) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) == APP_MSG_OK) {
    dict_write_int32(out, MESSAGE_KEY_DeleteTimer, idx);
    app_message_outbox_send();
  }
}

// Tell the phone to overwrite timer `idx` with a new duration (`secs`), keeping
// its current name. Best-effort, like Add/Delete.
static void send_update_timer(int32_t idx, int32_t secs, const char *name) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) == APP_MSG_OK) {
    dict_write_int32(out, MESSAGE_KEY_UpdateTimerIndex, idx);
    dict_write_int32(out, MESSAGE_KEY_UpdateTimerSeconds, secs);
    if (name) { dict_write_cstring(out, MESSAGE_KEY_UpdateTimerName, name); }
    app_message_outbox_send();
  }
}

// Remove the timer at `idx`, shifting the tail down. Caller persists + re-sorts.
static void remove_timer_at(int idx) {
  if (idx < 0 || idx >= s_count) { return; }
  for (int i = idx; i < s_count - 1; i++) {
    s_timers[i] = s_timers[i + 1];
    s_delete_on_finish[i] = s_delete_on_finish[i + 1];
    s_vibration_enabled[i] = s_vibration_enabled[i + 1];
    s_sound_enabled[i] = s_sound_enabled[i + 1];
    s_unnamed_star[i] = s_unnamed_star[i + 1];
  }
  s_count--;
  s_delete_on_finish[s_count] = false;
  s_vibration_enabled[s_count] = false;
  s_sound_enabled[s_count] = false;
  s_unnamed_star[s_count] = -1;
  // Keep the draft-tracking index valid across the shift: clear it if the draft
  // itself was removed, decrement it if a lower row was removed. Prevents
  // s_new_timer_idx from desyncing (e.g. an alarm snooze re-points s_detail_idx
  // to a fired timer mid-draft; a later delete would otherwise leave
  // s_new_timer_idx pointing at the wrong row).
  if (idx == s_new_timer_idx) { s_new_timer_idx = -1; }
  else if (s_new_timer_idx > idx) { s_new_timer_idx--; }
  if (idx == s_menu_selected_timer_idx) {
    // The removed timer's slot is now occupied by the next item (everything
    // shifted down one), so keep the index as-is to land on it; only fall
    // back to the previous item (or "+ New timer") if the removed timer was
    // the last row.
    s_menu_selected_timer_idx = (idx < s_count) ? (int16_t)idx
      : (s_count > 0 ? (int16_t)(s_count - 1) : -1);
  }
  else if (s_menu_selected_timer_idx > idx) { s_menu_selected_timer_idx--; }
  // Same fixup for the detail/run-control window's timer index. Most callers
  // already invalidate this themselves right before/after removing the timer
  // whose detail window is open (and close that window in the same breath),
  // so this mainly guards callers that delete a *different* timer than the
  // one currently shown (e.g. alarm_stop chaining through a queue) - without
  // it, s_detail_idx could end up out of range or silently repointed at the
  // wrong row after the shift.
  if (idx == s_detail_idx) { s_detail_idx = -1; }
  else if (s_detail_idx > idx) { s_detail_idx--; }
}

static void start_as_new(int32_t secs, bool save_to_phone, const char *name) {
  if (s_count >= MAX_TIMERS) {
    return;   // List full: nothing to create. (Keep it simple — no new row.)
  }
  if (secs < 0) { secs = 0; }
  int idx = s_count;
  Timer *t = &s_timers[idx];
  memset(t, 0, sizeof(*t));
  if (name) {
    strncpy(t->name, name, NAME_LEN);
    t->name[NAME_LEN] = '\0';
  } else {
    t->name[0] = 0;
  }
  t->duration = secs;
  t->remaining = secs;
  t->state = TS_IDLE;
  t->custom = true;
  t->id = next_watch_timer_id();
  s_delete_on_finish[idx] = !save_to_phone;
  s_vibration_enabled[idx] = s_default_vibration_enabled;
  s_sound_enabled[idx] = s_default_sound_enabled;
  s_unnamed_star[idx] = -1;
  s_count++;
  assign_unnamed_star_for_duration(idx, t->duration);
  StartTailResult str = START_OK;
  if (s_run_on_create) {
    start_with_secs(t, launch_adjust_start_secs_for_timer(t, secs));
    str = finish_start_tail(idx);
  } else {
    // finish_start_tail() (above) is what rebuilds s_order and reloads the menu -
    // skipping it here (run-on-create off) left s_order stale for the new row,
    // so select_timer_row() below couldn't find it and silently skipped the
    // reload, making the list look like it hadn't grown (missing/duplicate rows,
    // broken up/down) until the next full reload_ui(). Do the same persist+reload
    // here, minus the sweep/alarm steps that only apply to a just-started timer.
    persist_all(); rearm_wakeup(); ensure_ticking(); reload_ui();
  }
  if (save_to_phone) { send_add_timer(secs, t->name, t->id); }
  if (str == START_FIRED) { return; }
  select_timer_row(idx);
  if (s_run_on_create && start_returns_to_watchface(idx)) { show_start_confirmation(idx); }   // flash -> watchface
  else if (s_detail_window && window_stack_contains_window(s_detail_window)) {
    window_stack_remove(s_detail_window, true);           // back to the list
  }
}

static void apply_overwrite_only(int idx, int32_t secs, const char *name) {
  if (idx < 0 || idx >= s_count) { return; }
  if (secs < 0) { secs = 0; }
  bool was_delete_on_finish = s_delete_on_finish[idx];
  Timer *t = &s_timers[idx];
  if (name) {
    strncpy(t->name, name, NAME_LEN);
    t->name[NAME_LEN] = '\0';
  }
  t->duration = secs;
  if (t->state == TS_IDLE) { t->remaining = secs; }
  t->last_used = now_s();
  assign_unnamed_star_for_duration(idx, t->duration);
  s_delete_on_finish[idx] = was_delete_on_finish;
  persist_all();
  rearm_wakeup();
  reload_ui();
  if (!was_delete_on_finish) { send_update_timer(idx, secs, name); }
  window_stack_remove(s_detail_window, true);
}

// "+ New timer" action: create an unnamed IDLE draft timer (default 1:00) held in
// RAM only (not persisted, not sent to the phone) and open the time dial first.
// The draft is committed by Start/Save actions, or discarded on BACK.
static void create_new_timer(void) {
  if (s_count >= MAX_TIMERS) { return; }   // list full: no-op
  int idx = s_count;
  Timer *t = &s_timers[idx];
  memset(t, 0, sizeof(*t));
  t->name[0] = 0;
  t->duration = 60; t->remaining = 60;     // default 1:00
  t->state = TS_IDLE;
  t->custom = true;                        // survive a mid-draft config reconcile
  t->id = next_watch_timer_id();
  t->last_used = now_s();
  s_delete_on_finish[idx] = s_default_finish_delete; // seeded from the "Default action after timer finishes" setting
  s_vibration_enabled[idx] = s_default_vibration_enabled;
  s_sound_enabled[idx] = s_default_sound_enabled;
  s_unnamed_star[idx] = -1;
  s_count++;
  s_new_timer_idx = idx;
  reload_ui();
  open_dial_window(idx, DSTYLE_LONG_NEW);
}

static void empty_hint_update_proc(Layer *layer, GContext *gctx) {
  GRect b = layer_get_bounds(layer);
  if (b.size.h <= 32) { return; }
  const GFont f = fonts_get_system_font(FONT_KEY_GOTHIC_24);
  const char *msg = NULL;
  // Hint text starts below all list content (the leading "+ New timer" row
  // plus every timer's primary/detail rows) — ml_row_top_for's scan stops as
  // soon as ml_row_info_for runs out of rows, so an over-large bound is safe.
  int free_top = ml_row_top_for((uint16_t)(s_count * 2 + 2), s_menu_selected_timer_idx);
  GRect area = GRect(8, free_top, b.size.w - 16, b.size.h - free_top);
  if (s_count == 0) {
    msg =
      "Configure timers by\n"
      "- \"+ New timer\",\n"
      "- the phone, or\n"
      "- touch";
  } else if (s_count == 1) {
    msg =
      "- Short-press to start or\n"
      "  control running\n"
      "- Long-press to edit";
  } else {
    return;
  }
  if (area.size.h <= 20) { return; }

  GSize sz = graphics_text_layout_get_content_size(
    msg, f, GRect(0, 0, area.size.w, 200), GTextOverflowModeWordWrap, GTextAlignmentLeft);
  int w = sz.w;
  if (w > area.size.w) { w = area.size.w; }
  int x = area.origin.x + (area.size.w - w) / 2;
  // GOTHIC reserves headroom above the caps (see multitap_keyboard.c's font ladder), so a
  // measured content box still sits low when centered; lift it back to the optical middle.
  const int rise = 4;
  int y = area.origin.y + (area.size.h - sz.h) / 2 - rise;
  if (y < area.origin.y) { y = area.origin.y; }
  GRect hint = GRect(x, y, w, sz.h);
  graphics_context_set_text_color(gctx, GColorBlack);
  graphics_draw_text(gctx, msg, f, hint, GTextOverflowModeWordWrap, GTextAlignmentLeft, NULL);
}

// ---- window ----
static void window_load(Window *w) {
  rebuild_order();
  Layer *root = window_get_root_layer(w);
  GRect bounds = layer_get_bounds(root);
  GRect menu_bounds = bounds;
  menu_bounds.size.h = bottom_bar_top_for_bounds(bounds);
  s_menu = menu_layer_create(menu_bounds);
  menu_layer_set_callbacks(s_menu, NULL, (MenuLayerCallbacks){
    .get_num_rows = ml_num_rows,
    .get_cell_height = ml_cell_height,
    .draw_row = ml_draw_row,
    .select_click = ml_select,
    .select_long_click = ml_select_long,
    .selection_changed = ml_selection_changed,
  });
  menu_layer_set_click_config_onto_window(s_menu, w);
  layer_add_child(root, menu_layer_get_layer(s_menu));
  s_empty_hint_layer = layer_create(menu_bounds);
  layer_set_update_proc(s_empty_hint_layer, empty_hint_update_proc);
  layer_add_child(root, s_empty_hint_layer);
  s_main_bottom_bar_layer = layer_create(bottom_bar_rect_for_bounds(bounds));
  layer_set_update_proc(s_main_bottom_bar_layer, main_bottom_bar_update_proc);
  layer_add_child(root, s_main_bottom_bar_layer);
  s_menu_selected_timer_idx = (s_count > 0) ? s_order[0] : -1;
  s_menu_visual_valid = false;
  s_menu_internal_selection = true;
  menu_layer_set_selected_index(s_menu, (MenuIndex){ .section = 0, .row = 0 }, MenuRowAlignTop, false);
  s_menu_internal_selection = false;
  int y = 0, h = 0;
  if (ml_block_for_selection(s_menu_selected_timer_idx, &y, &h)) {
    s_menu_visual_y = (int16_t)y;
    s_menu_visual_h = (int16_t)h;
    s_menu_visual_valid = true;
  }
}
static void window_unload(Window *w) {
  ml_stop_animation();
  s_menu_visual_valid = false;
  if (s_main_bottom_bar_layer) { layer_destroy(s_main_bottom_bar_layer); s_main_bottom_bar_layer = NULL; }
  if (s_empty_hint_layer) { layer_destroy(s_empty_hint_layer); s_empty_hint_layer = NULL; }
  menu_layer_destroy(s_menu); s_menu = NULL;
}

static void main_appear(Window *w) {
  idle_appear(w);
  dial_touch_create(window_get_root_layer(w), main_touch_selected, note_user_input);
  dial_touch_enable(true);
}

static void main_disappear(Window *w) {
  idle_disappear(w);
  dial_touch_enable(false);
  dial_touch_destroy();
  if (s_main_touch_confirm_timer) {
    app_timer_cancel(s_main_touch_confirm_timer);
    s_main_touch_confirm_timer = NULL;
  }
}

static void init(void) {
  s_app_launch_s = now_s_ms(&s_app_launch_ms);
  s_last_input_s = s_app_launch_s;
  // Unconditionally clear any of our own wakeups still registered from a
  // previous session, before computing anything else - defends against a
  // stale PERSIST_KEY_WAKEUPID surviving an unclean app termination (crash,
  // forced kill, battery pull) that skipped deinit()'s own rearm_wakeup()
  // call, which would otherwise leak one of the device's 8 wakeup slots
  // indefinitely. Same defensive practice as the official Pebble Timer
  // app's own initialize() (wakeup_cancel_all() as the very first thing it
  // does) - only ever cancels THIS app's own wakeups, never another app's.
  wakeup_cancel_all();
  store_save_wakeup_id(-1);
  s_count = store_load(s_timers);
  memset(s_delete_on_finish, 0, sizeof(s_delete_on_finish));
  memset(s_vibration_enabled, 0, sizeof(s_vibration_enabled));
  memset(s_sound_enabled, 0, sizeof(s_sound_enabled));
  for (int i = 0; i < MAX_TIMERS; i++) { s_unnamed_star[i] = -1; }
  uint32_t em = store_load_delete_on_finish_mask();
  uint32_t vm = store_load_vibration_mask();
  uint32_t sm = store_load_sound_mask();
  for (int i = 0; i < s_count && i < 32; i++) {
    s_delete_on_finish[i] = (em & (1u << i)) != 0;
    s_vibration_enabled[i] = (vm & (1u << i)) != 0;
    s_sound_enabled[i] = (sm & (1u << i)) != 0;
    ensure_unnamed_star(i);
  }
  s_sort = (SortMode)store_load_sort();
  s_auto_return_start = store_load_autoreturn_start();
  s_auto_return_stop = store_load_autoreturn_stop();
  s_running_first = store_load_runningfirst();
  s_default_finish_delete = store_load_default_finish_delete();
  s_run_on_create = store_load_runoncreate();
  s_keyboard_on_new_timer = store_load_keyboard_new_timer();
  s_keyboard_on_main_touch = store_load_keyboard_main_touch();
  s_idle_timeout_sec = store_load_idleexit();
  s_overtime_stay_open = store_load_overtime_stay_open();
  s_battery_saver_sec = store_load_battery_saver();
  s_launch_sync = store_load_launchsync();
  s_next_local_id = store_load_next_local_id();
  s_vibe_pattern = store_load_vibe_pattern();
  s_audio_volume = store_load_audio_volume();
  s_default_vibration_enabled = store_load_default_vibration_enabled();
  s_default_sound_enabled = store_load_default_sound_enabled();
#ifdef SCREENSHOT_FIXTURES
  if (s_count == 0) {
    s_count = 3;
    memset(s_timers, 0, sizeof(s_timers));
    strcpy(s_timers[0].name, "Egg"); s_timers[0].duration = 300; s_timers[0].state = TS_RUNNING; s_timers[0].end_time = time(NULL) + 184; s_timers[0].last_used = time(NULL);
    strcpy(s_timers[1].name, "Tea"); s_timers[1].duration = 120; s_timers[1].state = TS_PAUSED; s_timers[1].remaining = 75; s_timers[1].last_used = time(NULL) - 10;
    strcpy(s_timers[2].name, "Laundry"); s_timers[2].duration = 3600; s_timers[2].state = TS_RUNNING; s_timers[2].end_time = time(NULL) - 300; s_timers[2].last_used = 0;
  }
#endif
  // If launched by a wakeup, the firing event was already consumed; sweep now.
  WakeupId wid; int32_t cookie;
  bool by_wakeup = wakeup_get_launch_event(&wid, &cookie);
  if (by_wakeup) { store_save_wakeup_id(-1); }
  int fired = sweep_expiries();
  if (fired) { persist_all(); }

  app_message_register_inbox_received(inbox_received);
  app_message_register_outbox_sent(outbox_sent);
  app_message_register_outbox_failed(outbox_failed);
  app_message_open(app_message_inbox_size_maximum(), app_message_outbox_size_maximum());
  request_config();   // pull config from the phone (covers app-closed-at-Save case)

  s_window = window_create();
  window_set_window_handlers(s_window, (WindowHandlers){ .load = window_load, .unload = window_unload,
    .appear = main_appear, .disappear = main_disappear });
  window_stack_push(s_window, true);
  rebuild_order();
  ensure_ticking();

  rearm_wakeup();

  // A timer finished since the app last closed -> show the alarm over the list and
  // buzz. This covers the wakeup-launched case AND a manual open where the wakeup
  // never fired (failed to arm / dropped by the firmware): sweep_expiries only
  // counts a RUNNING timer that has just crossed its end_time, so `fired` is a
  // genuine "you may have missed this finish" signal regardless of launch reason.
  // Only a genuine wakeup launch means nothing of ours was on screen before this
  // alarm - a manual open (even one that coincides with a missed expiry) means
  // the user deliberately launched the app, so dismissing should land on the
  // list, not exit back out. See alarm_dismiss_tail().
  if (fired) {
    if (by_wakeup) { s_alarm_from_wakeup_launch = true; }
    show_next_pending_alarm();
  }

#ifdef SCREENSHOT_FIXTURES
  // (list view fixture: 3 seeded timers above show on the list directly)
#endif
}

static void deinit(void) {
  if (s_tick) { app_timer_cancel(s_tick); }
  if (s_new_flow_label_timer) { app_timer_cancel(s_new_flow_label_timer); s_new_flow_label_timer = NULL; }
  idle_cancel();
  // TS_IDLE-guarded, matching every other s_new_timer_idx cleanup site
  // (dial/label BACK-without-save, etc.) - this must only ever discard a
  // genuinely abandoned, never-started draft, never a timer that's since
  // been started (s_new_timer_idx is always cleared by then - see
  // new_timer_label_result - so this should be unreachable today, but a
  // future change to that invariant would otherwise silently delete a
  // live, running timer and its wakeup the moment the app closes).
  if (s_new_timer_idx >= 0 && s_new_timer_idx < s_count
      && s_timers[s_new_timer_idx].state == TS_IDLE) {
    remove_timer_at(s_new_timer_idx);
  }
  persist_all();
  rearm_wakeup();   // final defensive re-arm for whichever running timer is soonest
  if (s_confirm_window) { window_destroy(s_confirm_window); }
  if (s_del_window) { window_destroy(s_del_window); }
  if (s_dial_window) { window_destroy(s_dial_window); }
  if (s_detail_window) { window_destroy(s_detail_window); }
  window_destroy(s_window);
}

int main(void) { init(); app_event_loop(); deinit(); }
