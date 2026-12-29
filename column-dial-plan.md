# Column touch dial: spec and implementation plan

Target repo: `truhanen/pebble-another-timer` (read at v2.3.0, commit `4724e3e`).
Status: shelved on 2026-12-29 after testing on the watch. Not merged; the radial
dial stays. Gesture logic, widget and phone setting are complete on branch
`column-touch-dial`. Commit 3 (functional tests and docs) was not started.

## Test result

Tested on the watch. The dial is good and works well, but it did not make
setting a duration faster. It was slightly slower than the radial dial, because
it needs several selections instead of only one.

## Idea

Set an h:mm:ss duration in one stroke. Each of the 5 digits has its own column,
with values rising upwards. Touch, drag up/down to choose, cross right to lock
the digit, lift to start. Pixel and timing values are starting points to tune
on a real Pebble Time 2 (200x228 px, 202 DPI).

## Layout

- Readout: top 28 px (y 0-27), h:mm:ss, active digit highlighted. Matches the
  existing `draw_title_row()` in `touch_dial/touch.c`.
- Grid: y 28-227 (200 px), 0 at the bottom.
- Columns i = 0..4: hours, tens of minutes, minutes, tens of seconds, seconds.
  Fixed 40 px each: x = 40i to 40i+39.
- Rows: 18 px each in every column, so equal digits line up. The 0 row is about
  double, 38 px. The tens columns
  (0-5) are empty above the 5; a touch there gives 5.
  - with h = 227 - y: h < 38 is 0, else (h - 38) / 18 + 1, at most the
    column's highest digit
- A row or column changes only 4 px past its border, so that a finger resting
  on a border doesn't flicker between two. This margin is not drawn.

Enlarging the active row and column was tried first and removed: they are
large enough without it.

## Gesture

1. Touch down in any column (see Layout). Earlier digits are 0.
2. Drag vertically to choose. A fast drag can pass several rows. Clamp y to the
   grid.
3. Cross right: lock the digit that was active 8 px before the crossing.
   Exception: if the finger has been in those last 8 px for over 200 ms, lock
   the current digit. It was chosen there on purpose.
4. Cross left: reopen the previous digit; all digits to its right reset to 0.
5. Lift: confirm. Unvisited digits are 0. Use the digit from 80 ms before the
   lift, to avoid lift jitter:
   - Never look back past the latest column crossing (either direction).
   - If the finger was still, use the last sample at or before the 80 ms mark.
   - If the final value or the looked-back value is 0:00:00, cancel.

The first crossing after touchdown also needs at least 16 px of horizontal
travel, in either direction. Otherwise a touch near a column edge crosses by
accident.

With the 4 px margin the digit depends on the path, not only on y. Store the
digit in each history sample instead of recomputing it from an old position.

Ignore moves and lifts until this widget has seen a touchdown: a window change
mid-touch can deliver the rest of a gesture to a new dial.

Interpolate between touch events: a fast drag can cross several columns
between two position updates.

## Cancel and ignore

- Cancel: lift at 0:00:00; window disappears mid-touch. There is no separate
  cancel area. The readout title says "Cancel" while the value is 0:00:00.
- Ignore: touches under 150 ms (same as the current `touchMinDurationMs`).

## Feedback

- Vibration: once at start, double on cancel. None on column change.
- Visual: highlight the active digit, with a band across the full width at that
  height. The finger covers the row, so the readout is the main feedback.

## Decisions for this app

- The original radial dial stays the default. Columns are selected on the phone
  config page (see "Phone setting").
- No 3 s undo window in v1: with auto-return on, the app closes about 1.1 s
  after start. Back-to-undo on the "Started" screen is a possible later step.
- Keep the existing button dial as the non-touch fallback.
- Columns are hidden until touch in every window. An idle grid in the
  "+ New timer" window would cover the button dial.
- Maximum 9:59:59 by touch. Longer timers still work with the buttons.

## Phone setting

The user picks the touch dial type on the phone config page. The original
radial dial is the default, for new installs and for existing users who update.

- Label: "Touch dial type". Options: "Radial" = 0 (default), "Columns" = 1.
- Applies to every place the touch dial opens: main view, "+ New timer" and
  editing an existing timer's duration.
- `src/ts/config_clay.ts`: `radiogroup` in the "Display" section, messageKey
  `TouchDialStyle`, `defaultValue: '0'`. Clay option values must be strings.
- `package.json`: append `TouchDialStyle` LAST in `messageKeys`.
  `emulator_configuration.mk` depends on key order.
- `src/ts/index.ts`: on save, `parseInt` with fallback 0, add to the dict and
  store in localStorage as `touch_dial_style`.
- `src/ts/config_sync.ts`: include it when resending config; missing value = 0.
- `src/c/timer_store.c/.h`: persist key 26 (22-25 are retired). A missing or
  unknown value loads as Radial. No schema bump needed.
- `src/c/main.c`: load at startup, and handle the key in the inbox. A message
  without the key leaves the current value unchanged.
- If the received value differs from the current one while a dial exists,
  recreate the dial once no touch is active. Do nothing when it is unchanged:
  the phone can resend the full config on launch.
- Tests in `tests/config_sync.test.js`: missing value gives 0, saved '1'
  gives 1; update the existing full-dict expectations.
- Check by hand: a fresh install and an update both show the radial dial;
  switching to Columns and back works and survives an app restart.

## Steps

### Commit 1: gesture logic

1. `src/c/column_dial/column_dial_calc.c/.h`: pure logic with no Pebble SDK
   dependency, like `timer_calc.c`. Layout, crossings with
   interpolation, undo, lift history, cancel.
2. `tests/test_column_dial_calc.c`, plain asserts, added to `make test_core`.
   Cover: 0:05:00, 0:25:00, 1:30:00, 0:01:45, undo, cancel at 0:00:00,
   multi-column and multi-row jumps, row hysteresis in both directions, first
   crossing travel, lift jitter, lift right after a crossing, lift after
   holding still, move/lift without touchdown, short touch, clamping above
   the grid.

### Commit 2: widget and phone setting

3. `src/c/column_dial/column_dial.c/.h`: drawing, touch subscription and
   vibration, under `#if PBL_TOUCH`. `TouchEvent` has no timestamp, so keep a
   small sample history stamped with `time_ms()`.
4. `src/c/dial_touch.c`: choose the dial at creation and remember the choice
   for enable/destroy/in_progress. The phone setting selects the style (see
   "Phone setting"), so no build-time flag is needed. Do not modify the vendored `touch_dial/`.
   Enabling must be idempotent: button handlers call it repeatedly.
   Invoke the callback as the handler's last action, and keep the 10 ms
   deferred confirm in `main.c`; it prevents a use-after-free.

### Gate: try it on the watch

5. Tune and measure on a real Pebble Time 2 (see the pass target below).
   Rows are only about 2.3 mm apart, so this is the main risk. If it fails,
   try fixes that keep direct touch: row magnification, or a fixed touch
   offset if misses are consistently in one direction. If it still
   fails, drop the feature. Do not start commit 3 before this passes.

### Commit 3: functional tests, docs

6. New `.seq` files using TOUCHDOWN / TOUCHMOVE / TOUCHUP (container-only):
   0:05:00, 0:25:00, undo, cancel, fast drag. Existing golden images should
   not change.
7. Update README, `CLAUDE.md` and screenshots.

## Tuning and open questions

- Pass target: at least 95% correct entries and under 3 s for the four
  durations above.
- Check the touch sampling rate, and redraw speed while dragging.
- Columns are hidden until touch, so the starting column is chosen blind.
  Recoverable by dragging. Test this on the watch before adding any hints.
- Check that the 16 px first-crossing travel prevents accidental crossings
  without making deliberate ones feel slow.
- Idea only, not planned: relative dragging, where movement changes the digit
  and absolute position does not matter. It avoids aiming at small rows, but
  loses touch-and-lift entry (touch 5, lift = 5 minutes) and needs long drags
  for high digits.
