// SPDX-License-Identifier: GPL-3.0-only
// Pure gesture logic for the column touch dial: one h:mm:ss digit per column,
// chosen by dragging vertically and locked by crossing into the next column.
// No Pebble SDK dependency, so it is host-testable (tests/test_column_dial_calc.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define CD_COLS 5                  // hours, 10 min, min, 10 s, s
#define CD_SCREEN_W 200
#define CD_GRID_TOP 28             // the readout is above this
#define CD_GRID_H 200              // y 28-227, digit 0 at the bottom
#define CD_COL_W 40
#define CD_ROW_H 18                // in every column; 0-5 columns leave the top empty
#define CD_ZERO_ROW_H 38           // the 0 row is about double: CD_GRID_H - 9 * CD_ROW_H

// How far past a border the finger must go before the row or column changes,
// so that a finger resting on a border doesn't flicker between two.
#define CD_HYSTERESIS_PX 4
#define CD_FIRST_CROSS_PX 16       // minimum horizontal travel for the first crossing
#define CD_LOCK_BACK_PX 8          // lock the digit active this far before the border...
#define CD_LOCK_BACK_MAX_MS 200    // ...unless the finger has lingered next to the border
#define CD_LIFT_BACK_MS 80         // confirm the digit from this long before the lift
#define CD_MIN_TOUCH_MS 150        // shorter touches are ignored

#define CD_HISTORY 16

typedef enum {
  CD_NONE = 0,   // no touch was in progress
  CD_IGNORED,    // touch too short
  CD_CANCELLED,  // lifted at 0:00:00
  CD_CONFIRMED,  // digits[] holds the chosen duration
} CdResult;

typedef struct {
  uint32_t t_ms;
  uint8_t digit;
} CdSample;

typedef struct {
  bool active;                   // a touch is in progress
  bool crossed;                  // at least one column crossing since touchdown
  uint8_t col;                   // active column, valid while `active`
  uint8_t digits[CD_COLS];       // current value; unvisited columns are 0
  int16_t x, y;                  // latest position, clamped to screen and grid
  int16_t down_x;
  uint32_t down_ms;
  uint8_t lock_digit;            // digit that crossing right would lock
  bool near_border;              // inside the last CD_LOCK_BACK_PX before the right border
  uint32_t near_border_ms;       // when the finger got there
  CdSample history[CD_HISTORY];  // digit changes since the latest crossing, oldest first
  uint8_t history_len;
} ColumnDial;

// `t_ms` is any monotonic millisecond clock; wraparound is fine.
void cd_reset(ColumnDial *d);    // also aborts a touch in progress
void cd_touch_down(ColumnDial *d, int x, int y, uint32_t t_ms);
// Returns the number of column crossings made by this move.
int cd_touch_move(ColumnDial *d, int x, int y, uint32_t t_ms);
CdResult cd_touch_up(ColumnDial *d, int x, int y, uint32_t t_ms);

bool cd_cancel_armed(const ColumnDial *d);   // lifting now would cancel
int32_t cd_total_seconds(const ColumnDial *d);

// Layout for drawing.
int cd_row_count(int col);
void cd_col_span(int col, int *x, int *w);
void cd_row_span(int row, int *y, int *h);
