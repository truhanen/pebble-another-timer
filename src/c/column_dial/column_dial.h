// SPDX-License-Identifier: GPL-3.0-only
// Column touch dial: a full-screen layer, hidden until touched, that sets a
// h:mm:ss duration in one stroke. Gesture rules are in column_dial_calc.h.
#pragma once

#include <pebble.h>

#if PBL_TOUCH

typedef void (*ColumnDialCallback)(uint8_t hours, uint8_t minutes, uint8_t seconds);

void column_dial_create(Layer *parent, ColumnDialCallback callback);
void column_dial_destroy(void);
// Safe to call repeatedly. Disabling drops a touch in progress.
void column_dial_enable(bool enable);
bool column_dial_in_progress(void);

#endif // PBL_TOUCH
