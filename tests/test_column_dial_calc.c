// SPDX-License-Identifier: GPL-3.0-only
#include "column_dial/column_dial_calc.h"
#include <assert.h>
#include <stdio.h>

// y for a height above the bottom of the grid
#define H(h) (227 - (h))

static ColumnDial d;

static void down(int x, int h) { cd_touch_down(&d, x, H(h), 1000); }

// Lifts in place after holding still, long enough for both time limits.
static CdResult lift_after_hold(uint32_t last_ms) {
  return cd_touch_up(&d, d.x, d.y, last_ms + 500);
}

static void test_durations(void) {
  // 0:05:00: touch the 5 and lift
  down(100, 110);
  assert(d.col == 2 && d.digits[2] == 5);
  assert(lift_after_hold(1000) == CD_CONFIRMED && cd_total_seconds(&d) == 300);
  assert(!d.active);

  // 0:25:00
  down(60, 65);
  assert(d.col == 1 && d.digits[1] == 2);
  assert(cd_touch_move(&d, 100, H(65), 1200) == 1);
  assert(d.col == 2 && d.digits[2] == 2);
  assert(cd_touch_move(&d, 100, H(119), 1400) == 0);
  assert(lift_after_hold(1400) == CD_CONFIRMED && cd_total_seconds(&d) == 25 * 60);

  // 1:30:00
  down(20, 47);
  assert(cd_touch_move(&d, 60, H(47), 1200) == 1);
  cd_touch_move(&d, 60, H(83), 1400);
  assert(lift_after_hold(1400) == CD_CONFIRMED && cd_total_seconds(&d) == 90 * 60);

  // 0:01:45
  down(100, 47);
  assert(cd_touch_move(&d, 140, H(47), 1200) == 1);
  cd_touch_move(&d, 140, H(101), 1400);
  assert(cd_touch_move(&d, 180, H(101), 1600) == 1);
  cd_touch_move(&d, 180, H(119), 1800);
  assert(lift_after_hold(1800) == CD_CONFIRMED && cd_total_seconds(&d) == 105);

  // 9:59:59 is the maximum: sweep along the top
  down(20, 199);
  assert(cd_touch_move(&d, 199, H(199), 1200) == 4);
  assert(lift_after_hold(1200) == CD_CONFIRMED && cd_total_seconds(&d) == 35999);
}

static void test_undo_and_cancel(void) {
  // Crossing left reopens the previous digit and clears the one left behind.
  down(60, 65);
  cd_touch_move(&d, 100, H(65), 1200);
  assert(d.digits[1] == 2 && d.digits[2] == 2);
  assert(cd_touch_move(&d, 76, H(65), 1400) == 0);
  assert(cd_touch_move(&d, 75, H(65), 1500) == 1);
  assert(d.col == 1 && d.digits[1] == 2 && d.digits[2] == 0);
  cd_touch_move(&d, 75, H(83), 1600);
  assert(lift_after_hold(1600) == CD_CONFIRMED && cd_total_seconds(&d) == 30 * 60);

  // Lifting at 0:00:00 cancels, wherever the finger is.
  down(100, 5);
  assert(cd_cancel_armed(&d));
  assert(lift_after_hold(1000) == CD_CANCELLED);
  down(100, 110);
  assert(!cd_cancel_armed(&d));
  cd_touch_move(&d, 100, H(5), 1200);
  assert(cd_cancel_armed(&d));
  assert(lift_after_hold(1200) == CD_CANCELLED);

  // A zero in the active column alone doesn't cancel.
  down(60, 65);
  cd_touch_move(&d, 100, H(65), 1200);
  cd_touch_move(&d, 100, H(5), 1400);
  assert(!cd_cancel_armed(&d));
  assert(lift_after_hold(1400) == CD_CONFIRMED && cd_total_seconds(&d) == 20 * 60);

  // From a full value: sweep left, then down.
  down(20, 199);
  cd_touch_move(&d, 199, H(199), 1200);
  assert(cd_touch_move(&d, 0, H(199), 1400) == 4);
  cd_touch_move(&d, 0, H(0), 1600);
  assert(lift_after_hold(1600) == CD_CANCELLED);

  // The left edge is an ordinary part of the hours column.
  down(0, 110);
  assert(lift_after_hold(1000) == CD_CONFIRMED && cd_total_seconds(&d) == 5 * 3600);

  // 0:00:00 cancels even if it was reached, or left, just before the lift.
  down(100, 110);
  assert(cd_touch_up(&d, 100, H(5), 1500) == CD_CANCELLED);
  down(100, 5);
  assert(cd_touch_up(&d, 100, H(47), 1500) == CD_CANCELLED);
}

static void test_rows(void) {
  // Rows change 4 px past the border, in both directions.
  down(100, 110);
  cd_touch_move(&d, 100, H(131), 1100);  assert(d.digits[2] == 5);
  cd_touch_move(&d, 100, H(132), 1200);  assert(d.digits[2] == 6);
  cd_touch_move(&d, 100, H(124), 1300);  assert(d.digits[2] == 6);
  cd_touch_move(&d, 100, H(123), 1400);  assert(d.digits[2] == 5);

  // The 0 row is 38 px, the others 18.
  down(100, 37);                         assert(d.digits[2] == 0);
  cd_touch_move(&d, 100, H(41), 1100);   assert(d.digits[2] == 0);
  cd_touch_move(&d, 100, H(42), 1200);   assert(d.digits[2] == 1);
  cd_touch_move(&d, 100, H(34), 1300);   assert(d.digits[2] == 1);
  cd_touch_move(&d, 100, H(33), 1400);   assert(d.digits[2] == 0);
  down(100, 38);                         assert(d.digits[2] == 1);
  down(100, 55);                         assert(d.digits[2] == 1);
  down(100, 56);                         assert(d.digits[2] == 2);

  // Same row heights in a 0-5 column; everything above the 5 is a 5.
  down(60, 65);
  cd_touch_move(&d, 60, H(77), 1100);    assert(d.digits[1] == 2);
  cd_touch_move(&d, 60, H(78), 1200);    assert(d.digits[1] == 3);
  cd_touch_move(&d, 60, H(70), 1300);    assert(d.digits[1] == 3);
  cd_touch_move(&d, 60, H(69), 1400);    assert(d.digits[1] == 2);
  cd_touch_move(&d, 60, H(199), 1500);   assert(d.digits[1] == 5);
  cd_touch_move(&d, 60, H(106), 1600);   assert(d.digits[1] == 5);
  cd_touch_move(&d, 60, H(105), 1700);   assert(d.digits[1] == 4);

  // One event can pass every row; positions outside the grid are clamped.
  down(100, 0);
  assert(d.digits[2] == 0);
  cd_touch_move(&d, 100, 0, 1100);       assert(d.digits[2] == 9);
  cd_touch_move(&d, 100, 400, 1200);     assert(d.digits[2] == 0);
  cd_touch_down(&d, 60, 0, 1000);        assert(d.digits[1] == 5);
}

static void test_columns(void) {
  for (int c = 0; c < CD_COLS; c++) {
    down(40 * c, 100);      assert(d.col == c);
    down(40 * c + 39, 100); assert(d.col == c);
  }
  cd_touch_down(&d, 500, 100, 1000);
  assert(d.col == 4);

  // A diagonal jump gets each digit from the height at that border.
  down(20, 10);
  assert(cd_touch_move(&d, 180, H(110), 1200) == 4);
  assert(d.digits[0] < d.digits[2] && d.digits[2] < d.digits[4]);
  assert(d.digits[1] < d.digits[3]);

  // First crossing needs 16 px of travel, even right next to a border.
  down(159, 80);
  assert(cd_touch_move(&d, 174, H(80), 1100) == 0 && d.col == 3);
  assert(cd_touch_move(&d, 175, H(80), 1200) == 1 && d.col == 4);
  // Later crossings need 4 px past the border.
  assert(cd_touch_move(&d, 156, H(80), 1300) == 0);
  assert(cd_touch_move(&d, 155, H(80), 1300) == 1 && d.col == 3);
  assert(cd_touch_move(&d, 163, H(80), 1400) == 0);
  assert(cd_touch_move(&d, 164, H(80), 1400) == 1 && d.col == 4);
  // Same to the left.
  down(40, 80);
  assert(cd_touch_move(&d, 24, H(80), 1100) == 0 && d.col == 1);
  assert(cd_touch_move(&d, 23, H(80), 1200) == 1 && d.col == 0);
}

static void test_lock(void) {
  // Crossing at x=124. Slipping a row in the last 8 px doesn't change the digit.
  down(100, 110);
  cd_touch_move(&d, 116, H(120), 1200);
  cd_touch_move(&d, 120, H(135), 1220);
  assert(d.digits[2] == 6);
  cd_touch_move(&d, 125, H(135), 1240);
  assert(d.col == 3 && d.digits[2] == 5);

  // Resting outside the zone and then jumping still uses the digit from there.
  down(100, 110);
  cd_touch_move(&d, 116, H(120), 1200);
  cd_touch_move(&d, 125, H(135), 5000);
  assert(d.col == 3 && d.digits[2] == 5);

  // Lingering next to the border and changing the digit there is deliberate.
  down(100, 110);
  cd_touch_move(&d, 120, H(110), 1200);
  cd_touch_move(&d, 120, H(150), 1500);
  assert(d.digits[2] == 7);
  cd_touch_move(&d, 125, H(150), 1600);
  assert(d.col == 3 && d.digits[2] == 7);
}

static void test_lift(void) {
  // A row change in the last 80 ms is jitter, including in the lift itself.
  down(100, 110);
  cd_touch_move(&d, 100, H(135), 1500);
  assert(d.digits[2] == 6);
  assert(cd_touch_up(&d, 100, H(135), 1579) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 5 * 60);
  down(100, 110);
  assert(cd_touch_up(&d, 100, H(135), 1500) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 5 * 60);

  // At 80 ms it counts, with no events needed in between.
  down(100, 110);
  cd_touch_move(&d, 100, H(135), 1500);
  assert(cd_touch_up(&d, 100, H(135), 1580) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 6 * 60);

  // Right after a crossing: never look back into the previous column.
  down(60, 65);
  cd_touch_move(&d, 100, H(65), 1500);
  cd_touch_move(&d, 100, H(119), 1510);
  assert(d.digits[2] == 5);
  assert(cd_touch_up(&d, 100, H(119), 1520) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 22 * 60);

  // More changes than the history holds.
  down(100, 0);
  uint32_t t = 1000;
  for (int i = 0; i < 30; i++) { t += 10; cd_touch_move(&d, 100, H(i % 2 ? 0 : 199), t); }
  cd_touch_move(&d, 100, H(110), t + 10);
  uint8_t settled = d.digits[2];
  lift_after_hold(t + 10);
  assert(cd_total_seconds(&d) == settled * 60);

  // Short touches are ignored, also at 0:00:00.
  down(100, 110);
  assert(cd_touch_up(&d, 100, H(110), 1149) == CD_IGNORED);
  down(100, 110);
  assert(cd_touch_up(&d, 100, H(110), 1150) == CD_CONFIRMED);
  down(100, 5);
  assert(cd_touch_up(&d, 100, H(5), 1100) == CD_IGNORED);

  // The clock may wrap mid-touch.
  cd_touch_down(&d, 100, H(110), UINT32_MAX - 100);
  cd_touch_move(&d, 100, H(135), UINT32_MAX - 10);
  assert(cd_touch_up(&d, 100, H(135), 200) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 6 * 60);
}

static void test_no_touchdown(void) {
  cd_reset(&d);
  assert(cd_touch_move(&d, 180, H(100), 1000) == 0 && !d.active);
  assert(cd_touch_up(&d, 180, H(100), 2000) == CD_NONE);
  assert(cd_total_seconds(&d) == 0);
  // Aborted mid-touch: the rest of the gesture is dropped.
  down(100, 110);
  cd_reset(&d);
  cd_touch_move(&d, 100, H(100), 1200);
  assert(cd_touch_up(&d, 100, H(100), 2000) == CD_NONE);
}

static void test_layout(void) {
  // Columns and rows tile the grid with no gaps.
  int edge = 0;
  for (int c = 0; c < CD_COLS; c++) {
    int x, w;
    cd_col_span(c, &x, &w);
    assert(x == edge && w > 0);
    edge += w;
    int bottom = 228;
    for (int r = 0; r < cd_row_count(c); r++) {
      int y, h;
      cd_row_span(r, &y, &h);
      assert(h == (r == 0 ? 38 : 18) && y + h == bottom);
      bottom = y;
    }
    assert(bottom == (cd_row_count(c) == 6 ? 100 : 28));
    // The drawn row is the one a touch there picks.
    for (int h = 0; h < 228 - bottom; h++) {
      int y, rh;
      down(x, h);
      cd_row_span(d.digits[c], &y, &rh);
      assert(H(h) >= y && H(h) < y + rh);
    }
  }
  assert(edge == 200);
}

int main(void) {
  test_durations();
  test_undo_and_cancel();
  test_rows();
  test_columns();
  test_lock();
  test_lift();
  test_no_touchdown();
  test_layout();
  printf("All column_dial_calc tests passed\n");
  return 0;
}
