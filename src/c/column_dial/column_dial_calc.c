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

// Lowest height above the grid bottom that belongs to `row`.
static int row_bottom(int row) {
  return row == 0 ? 0 : CD_ZERO_ROW_H + (row - 1) * CD_ROW_H;
}

// Picks the digit on touchdown and on entering a column. Above the top row of
// a 0-5 column that is 5.
static uint8_t digit_at(int col, int y) {
  int h = GRID_BOTTOM - y;
  if (h < CD_ZERO_ROW_H) { return 0; }
  return (uint8_t)clamp((h - CD_ZERO_ROW_H) / CD_ROW_H + 1, 1, cd_row_count(col) - 1);
}

// The borders that change the column, widened until the first crossing so that
// a touch landing next to one doesn't cross by accident.
static int right_border(const ColumnDial *d) {
  int border = (d->col + 1) * CD_COL_W + CD_HYSTERESIS_PX;
  int min = d->down_x + CD_FIRST_CROSS_PX;
  return (!d->crossed && min > border) ? min : border;
}

static int left_border(const ColumnDial *d) {
  int border = d->col * CD_COL_W - CD_HYSTERESIS_PX;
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
  d->digits[col] = digit_at(col, d->y);
  d->lock_digit = d->digits[col];
  d->near_border = false;
  d->history_len = 0;
  push_history(d, t_ms);
}

static void update_row(ColumnDial *d, uint32_t t_ms) {
  int h = GRID_BOTTOM - d->y;
  int r = d->digits[d->col];
  while (r < cd_row_count(d->col) - 1 && h >= row_bottom(r + 1) + CD_HYSTERESIS_PX) { r++; }
  while (r > 0 && h < row_bottom(r) - CD_HYSTERESIS_PX) { r--; }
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
  enter_column(d, d->x / CD_COL_W, t_ms);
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
  return d->active && cd_total_seconds(d) == 0;
}

int32_t cd_total_seconds(const ColumnDial *d) {
  return d->digits[0] * 3600 + (d->digits[1] * 10 + d->digits[2]) * 60
       + d->digits[3] * 10 + d->digits[4];
}

void cd_col_span(int col, int *x, int *w) {
  *x = col * CD_COL_W;
  *w = CD_COL_W;
}

void cd_row_span(int row, int *y, int *h) {
  *y = GRID_BOTTOM + 1 - row_bottom(row + 1);
  *h = row_bottom(row + 1) - row_bottom(row);
}
