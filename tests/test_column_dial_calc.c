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
  down(105, 110);
  assert(d.col == 2 && d.digits[2] == 5);
  assert(lift_after_hold(1000) == CD_CONFIRMED && cd_total_seconds(&d) == 300);
  assert(!d.active);

  // 0:25:00
  down(67, 80);
  assert(d.col == 1 && d.digits[1] == 2);
  assert(cd_touch_move(&d, 115, H(80), 1200) == 1);
  assert(d.col == 2 && d.digits[2] == 4);
  assert(cd_touch_move(&d, 115, H(112), 1400) == 0);
  assert(lift_after_hold(1400) == CD_CONFIRMED && cd_total_seconds(&d) == 25 * 60);

  // 1:30:00
  down(30, 30);
  assert(cd_touch_move(&d, 90, H(30), 1200) == 1);
  cd_touch_move(&d, 90, H(115), 1400);
  assert(lift_after_hold(1400) == CD_CONFIRMED && cd_total_seconds(&d) == 90 * 60);

  // 0:01:45
  down(105, 30);
  assert(cd_touch_move(&d, 145, H(30), 1200) == 1);
  cd_touch_move(&d, 145, H(150), 1400);
  assert(cd_touch_move(&d, 175, H(150), 1600) == 1);
  cd_touch_move(&d, 175, H(100), 1800);
  assert(lift_after_hold(1800) == CD_CONFIRMED && cd_total_seconds(&d) == 105);

  // 9:59:59 is the maximum: sweep along the top
  down(30, 199);
  assert(cd_touch_move(&d, 199, H(199), 1200) == 4);
  assert(lift_after_hold(1200) == CD_CONFIRMED && cd_total_seconds(&d) == 35999);
}

static void test_undo_and_cancel(void) {
  // Crossing left reopens the previous digit and clears the one left behind.
  down(67, 80);
  cd_touch_move(&d, 115, H(80), 1200);
  assert(d.digits[1] == 2 && d.digits[2] == 4);
  assert(cd_touch_move(&d, 70, H(80), 1400) == 0);   // border itself still belongs to col 2
  assert(cd_touch_move(&d, 69, H(80), 1500) == 1);
  assert(d.col == 1 && d.digits[1] == 2 && d.digits[2] == 0);
  cd_touch_move(&d, 69, H(120), 1600);
  assert(lift_after_hold(1600) == CD_CONFIRMED && cd_total_seconds(&d) == 30 * 60);

  // Cancel strip is x 0-9.
  down(30, 110);
  cd_touch_move(&d, 10, H(110), 1200);
  assert(!cd_cancel_armed(&d));
  cd_touch_move(&d, 9, H(110), 1300);
  assert(cd_cancel_armed(&d));
  assert(lift_after_hold(1300) == CD_CANCELLED);

  // Leaving the strip disarms it.
  down(5, 110);
  assert(cd_cancel_armed(&d));
  cd_touch_move(&d, 30, H(110), 1200);
  assert(lift_after_hold(1200) == CD_CONFIRMED && cd_total_seconds(&d) == 5 * 3600);

  // Reachable from the last column in one sweep; everything is undone.
  down(180, 110);
  assert(cd_touch_move(&d, 0, H(110), 1200) == 4);
  assert(d.col == 0 && d.digits[4] == 0);
  assert(lift_after_hold(1200) == CD_CANCELLED);

  // The final position decides cancel, in both directions.
  down(30, 110);
  cd_touch_move(&d, 5, H(110), 1500);
  assert(cd_touch_up(&d, 12, H(110), 1510) == CD_CONFIRMED);
  down(30, 110);
  cd_touch_move(&d, 12, H(110), 1500);
  assert(cd_touch_up(&d, 5, H(110), 1510) == CD_CANCELLED);

  // 0:00:00
  down(105, 5);
  assert(lift_after_hold(1000) == CD_CANCELLED);
}

static void test_rows(void) {
  // 0-9: up at 18r+38, back down below 18r.
  down(105, 110);
  cd_touch_move(&d, 105, H(127), 1100);  assert(d.digits[2] == 5);
  cd_touch_move(&d, 105, H(128), 1200);  assert(d.digits[2] == 6);
  cd_touch_move(&d, 105, H(108), 1300);  assert(d.digits[2] == 6);
  cd_touch_move(&d, 105, H(107), 1400);  assert(d.digits[2] == 5);

  // 0-5: up at 30r+50, back down below 30r.
  down(67, 80);
  cd_touch_move(&d, 67, H(109), 1100);   assert(d.digits[1] == 2);
  cd_touch_move(&d, 67, H(110), 1200);   assert(d.digits[1] == 3);
  cd_touch_move(&d, 67, H(90), 1300);    assert(d.digits[1] == 3);
  cd_touch_move(&d, 67, H(89), 1400);    assert(d.digits[1] == 2);

  // One event can pass every row; positions outside the grid are clamped.
  down(105, 0);
  assert(d.digits[2] == 0);
  cd_touch_move(&d, 105, 0, 1100);       assert(d.digits[2] == 9);
  cd_touch_move(&d, 105, 400, 1200);     assert(d.digits[2] == 0);
  cd_touch_down(&d, 67, 0, 1000);        assert(d.digits[1] == 5);
}

static void test_columns(void) {
  // Idle columns decide where a touch starts.
  for (int c = 0; c < CD_COLS; c++) {
    down(10 + 38 * c, 100);      assert(d.col == c);
    down(10 + 38 * c + 37, 100); assert(d.col == c);
  }
  cd_touch_down(&d, 500, 100, 1000);
  assert(d.col == 4);

  // A diagonal jump gets each digit from the height at that border.
  down(30, 10);
  assert(cd_touch_move(&d, 180, H(190), 1200) == 4);
  assert(d.digits[0] < d.digits[2] && d.digits[2] < d.digits[4]);
  assert(d.digits[1] < d.digits[3]);

  // First crossing needs 16 px of travel. x=161 is only 9 px from the border.
  down(161, 80);
  assert(cd_touch_move(&d, 176, H(80), 1100) == 0 && d.col == 3);
  assert(cd_touch_move(&d, 177, H(80), 1200) == 1 && d.col == 4);
  // Later crossings use the plain border.
  assert(cd_touch_move(&d, 129, H(80), 1300) == 1 && d.col == 3);
  assert(cd_touch_move(&d, 170, H(80), 1400) == 1 && d.col == 4);
  // Same to the left: x=48 is 8 px from the border.
  down(48, 80);
  assert(cd_touch_move(&d, 32, H(80), 1100) == 0 && d.col == 1);
  assert(cd_touch_move(&d, 31, H(80), 1200) == 1 && d.col == 0);
}

static void test_lock(void) {
  // Border at x=140. Slipping a row in the last 8 px doesn't change the digit.
  down(105, 110);
  cd_touch_move(&d, 132, H(125), 1200);
  cd_touch_move(&d, 136, H(130), 1220);
  assert(d.digits[2] == 6);
  cd_touch_move(&d, 141, H(130), 1240);
  assert(d.col == 3 && d.digits[2] == 5);

  // Resting outside the zone and then jumping still uses the digit from there.
  down(105, 110);
  cd_touch_move(&d, 132, H(125), 1200);
  cd_touch_move(&d, 141, H(130), 5000);
  assert(d.col == 3 && d.digits[2] == 5);

  // Lingering next to the border and changing the digit there is deliberate.
  down(105, 110);
  cd_touch_move(&d, 136, H(110), 1200);
  cd_touch_move(&d, 136, H(150), 1500);
  assert(d.digits[2] == 7);
  cd_touch_move(&d, 141, H(150), 1600);
  assert(d.col == 3 && d.digits[2] == 7);
}

static void test_lift(void) {
  // A row change in the last 80 ms is jitter, including in the lift itself.
  down(105, 110);
  cd_touch_move(&d, 105, H(130), 1500);
  assert(d.digits[2] == 6);
  assert(cd_touch_up(&d, 105, H(130), 1579) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 5 * 60);
  down(105, 110);
  assert(cd_touch_up(&d, 105, H(130), 1500) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 5 * 60);

  // At 80 ms it counts, with no events needed in between.
  down(105, 110);
  cd_touch_move(&d, 105, H(130), 1500);
  assert(cd_touch_up(&d, 105, H(130), 1580) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 6 * 60);

  // Right after a crossing: never look back into the previous column.
  down(67, 80);
  cd_touch_move(&d, 115, H(80), 1500);
  cd_touch_move(&d, 115, H(112), 1510);
  assert(d.digits[2] == 5);
  assert(cd_touch_up(&d, 115, H(112), 1520) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 24 * 60);

  // More changes than the history holds.
  down(105, 0);
  uint32_t t = 1000;
  for (int i = 0; i < 30; i++) { t += 10; cd_touch_move(&d, 105, H(i % 2 ? 0 : 199), t); }
  cd_touch_move(&d, 105, H(110), t + 10);
  uint8_t settled = d.digits[2];
  lift_after_hold(t + 10);
  assert(cd_total_seconds(&d) == settled * 60);

  // Short touches are ignored, also in the cancel strip.
  down(105, 110);
  assert(cd_touch_up(&d, 105, H(110), 1149) == CD_IGNORED);
  down(105, 110);
  assert(cd_touch_up(&d, 105, H(110), 1150) == CD_CONFIRMED);
  down(5, 110);
  assert(cd_touch_up(&d, 5, H(110), 1100) == CD_IGNORED);

  // The clock may wrap mid-touch.
  cd_touch_down(&d, 105, H(110), UINT32_MAX - 100);
  cd_touch_move(&d, 105, H(130), UINT32_MAX - 10);
  assert(cd_touch_up(&d, 105, H(130), 200) == CD_CONFIRMED);
  assert(cd_total_seconds(&d) == 6 * 60);
}

static void test_no_touchdown(void) {
  cd_reset(&d);
  assert(cd_touch_move(&d, 180, H(100), 1000) == 0 && !d.active);
  assert(cd_touch_up(&d, 180, H(100), 2000) == CD_NONE);
  assert(cd_total_seconds(&d) == 0);
  // Aborted mid-touch: the rest of the gesture is dropped.
  down(105, 110);
  cd_reset(&d);
  cd_touch_move(&d, 115, H(100), 1200);
  assert(cd_touch_up(&d, 115, H(100), 2000) == CD_NONE);
}

static void check_layout(void) {
  int edge = 10;
  for (int c = 0; c < CD_COLS; c++) {
    int x, w;
    cd_col_span(&d, c, &x, &w);
    assert(x == edge && w > 0);
    edge += w;
    int bottom = 228;
    for (int r = 0; r < cd_row_count(c); r++) {
      int y, h;
      cd_row_span(&d, c, r, &y, &h);
      assert(h > 0 && y + h == bottom);
      bottom = y;
    }
    assert(bottom == 28);
  }
  assert(edge == 200);
}

static void test_layout(void) {
  cd_reset(&d);
  check_layout();   // columns and rows tile the grid with no gaps
  for (int c = 0; c < CD_COLS; c++) {
    for (int h = 0; h < 200; h++) {
      int y, rh;
      cd_reset(&d);
      // Drawn idle rows match the digit a touch there picks.
      cd_touch_down(&d, 29 + 38 * c, H(h), 1000);
      uint8_t digit = d.digits[c];
      check_layout();
      // The finger is always inside the magnified row.
      cd_row_span(&d, c, digit, &y, &rh);
      assert(H(h) >= y && H(h) < y + rh);
      d.active = false;
      cd_row_span(&d, c, digit, &y, &rh);
      assert(H(h) >= y && H(h) < y + rh);
    }
  }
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
