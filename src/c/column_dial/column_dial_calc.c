// SPDX-License-Identifier: GPL-3.0-only
#include "column_dial_calc.h"
#include <string.h>

#define GRID_BOTTOM (CD_GRID_TOP + CD_GRID_H - 1)

static int clamp(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static int iabs(int v) {
  return v < 0 ? -v : v;
}

int cd_row_count(int col) {
  return (col == 1 || col == 3) ? 6 : 10;
}

// Height of a non-active row in the active column. The active row gets the rest.
static int small_row_h(int col) {
  return cd_row_count(col) == 6 ? 30 : 18;
}

static int big_row_h(int col) {
  return CD_GRID_H - (cd_row_count(col) - 1) * small_row_h(col);
}

// Equal-height rows: picks the digit on touchdown and on entering a column.
static uint8_t idle_digit(int col, int y) {
  return (uint8_t)((GRID_BOTTOM - y) * cd_row_count(col) / CD_GRID_H);
}

static int active_left(int col) {
  return CD_CANCEL_W + col * CD_COL_OTHER_W;
}

// The borders that change the column, widened until the first crossing so that
// a touch landing next to one doesn't cross by accident.
static int right_border(const ColumnDial *d) {
  int border = active_left(d->col) + CD_COL_ACTIVE_W;
  int min = d->down_x + CD_FIRST_CROSS_PX;
  return (!d->crossed && min > border) ? min : border;
}

static int left_border(const ColumnDial *d) {
  int border = active_left(d->col);
  int max = d->down_x - CD_FIRST_CROSS_PX;
  return (!d->crossed && max < border) ? max : border;
}

static void push_history(ColumnDial *d, uint32_t t_ms) {
  uint8_t digit = d->digits[d->col];
  if (d->history_len > 0 && d->history[d->history_len - 1].t_ms == t_ms) {
    d->history[d->history_len - 1].digit = digit;
    return;
  }
  if (d->history_len == CD_HISTORY) {
    memmove(d->history, d->history + 1, sizeof(d->history[0]) * (CD_HISTORY - 1));
    d->history_len--;
  }
  d->history[d->history_len++] = (CdSample){ .t_ms = t_ms, .digit = digit };
}

static void enter_column(ColumnDial *d, int col, uint32_t t_ms) {
  d->col = (uint8_t)col;
  d->digits[col] = idle_digit(col, d->y);
  d->lock_digit = d->digits[col];
  d->near_border = false;
  d->history_len = 0;
  push_history(d, t_ms);
}

// The row changes only when the finger leaves the magnified active row, so the
// digit depends on the path and not only on y.
static void update_row(ColumnDial *d, uint32_t t_ms) {
  int h = GRID_BOTTOM - d->y;
  int small = small_row_h(d->col);
  int big = big_row_h(d->col);
  int r = d->digits[d->col];
  while (r < cd_row_count(d->col) - 1 && h >= r * small + big) { r++; }
  while (r > 0 && h < r * small) { r--; }
  if (r != d->digits[d->col]) {
    d->digits[d->col] = (uint8_t)r;
    push_history(d, t_ms);
  }
}

// Handles one pixel of movement. Returns true on a column crossing.
static bool step(ColumnDial *d, uint32_t t_ms) {
  update_row(d, t_ms);
  if (d->col < CD_COLS - 1) {
    int border = right_border(d);
    if (d->x <= border - CD_LOCK_BACK_PX) {
      d->lock_digit = d->digits[d->col];
      d->near_border = false;
    } else if (!d->near_border) {
      d->near_border = true;
      d->near_border_ms = t_ms;
    }
    if (d->x >= border) {
      // A finger that lingered next to the border chose its digit there on
      // purpose, so keep that one.
      if (t_ms - d->near_border_ms <= CD_LOCK_BACK_MAX_MS) { d->digits[d->col] = d->lock_digit; }
      d->crossed = true;
      enter_column(d, d->col + 1, t_ms);
      return true;
    }
  }
  if (d->col > 0 && d->x < left_border(d)) {
    d->digits[d->col] = 0;
    d->crossed = true;
    enter_column(d, d->col - 1, t_ms);
    return true;
  }
  return false;
}

void cd_reset(ColumnDial *d) {
  memset(d, 0, sizeof(*d));
}

static void set_position(ColumnDial *d, int x, int y) {
  d->x = (int16_t)clamp(x, 0, CD_SCREEN_W - 1);
  d->y = (int16_t)clamp(y, CD_GRID_TOP, GRID_BOTTOM);
}

void cd_touch_down(ColumnDial *d, int x, int y, uint32_t t_ms) {
  cd_reset(d);
  set_position(d, x, y);
  d->active = true;
  d->down_x = d->x;
  d->down_ms = t_ms;
  enter_column(d, clamp((d->x - CD_CANCEL_W) / CD_COL_IDLE_W, 0, CD_COLS - 1), t_ms);
}

int cd_touch_move(ColumnDial *d, int x, int y, uint32_t t_ms) {
  if (!d->active) { return 0; }
  // Walk the straight line from the previous position one pixel at a time, so
  // a fast drag gets every crossing at the height where it happened.
  int x0 = d->x, y0 = d->y;
  int dx = clamp(x, 0, CD_SCREEN_W - 1) - x0;
  int dy = clamp(y, CD_GRID_TOP, GRID_BOTTOM) - y0;
  int n = iabs(dx) > iabs(dy) ? iabs(dx) : iabs(dy);
  int crossings = 0;
  for (int i = 1; i <= n; i++) {
    set_position(d, x0 + dx * i / n, y0 + dy * i / n);
    if (step(d, t_ms)) { crossings++; }
  }
  return crossings;
}

CdResult cd_touch_up(ColumnDial *d, int x, int y, uint32_t t_ms) {
  if (!d->active) { return CD_NONE; }
  cd_touch_move(d, x, y, t_ms);
  bool cancel = cd_cancel_armed(d);
  d->active = false;
  if (t_ms - d->down_ms < CD_MIN_TOUCH_MS) { return CD_IGNORED; }
  if (cancel) { return CD_CANCELLED; }
  // Newest digit that is old enough, else the one the column was entered with.
  int i = d->history_len - 1;
  while (i > 0 && t_ms - d->history[i].t_ms < CD_LIFT_BACK_MS) { i--; }
  d->digits[d->col] = d->history[i].digit;
  return cd_total_seconds(d) > 0 ? CD_CONFIRMED : CD_CANCELLED;
}

bool cd_cancel_armed(const ColumnDial *d) {
  return d->active && d->x < CD_CANCEL_W;
}

int32_t cd_total_seconds(const ColumnDial *d) {
  return d->digits[0] * 3600 + (d->digits[1] * 10 + d->digits[2]) * 60
       + d->digits[3] * 10 + d->digits[4];
}

void cd_col_span(const ColumnDial *d, int col, int *x, int *w) {
  if (!d->active) {
    *x = CD_CANCEL_W + col * CD_COL_IDLE_W;
    *w = CD_COL_IDLE_W;
    return;
  }
  *x = active_left(col) + (col > d->col ? CD_COL_ACTIVE_W - CD_COL_OTHER_W : 0);
  *w = col == d->col ? CD_COL_ACTIVE_W : CD_COL_OTHER_W;
}

void cd_row_span(const ColumnDial *d, int col, int row, int *y, int *h) {
  int lo, hi;   // heights above the grid bottom, [lo, hi)
  if (d->active && col == d->col) {
    int small = small_row_h(col);
    int extra = big_row_h(col) - small;
    int r = d->digits[col];
    lo = row * small + (row > r ? extra : 0);
    hi = lo + small + (row == r ? extra : 0);
  } else {
    int rows = cd_row_count(col);
    lo = (row * CD_GRID_H + rows - 1) / rows;
    hi = ((row + 1) * CD_GRID_H + rows - 1) / rows;
  }
  *y = GRID_BOTTOM + 1 - hi;
  *h = hi - lo;
}
