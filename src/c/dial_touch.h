// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <pebble.h>

typedef void (*DialTouchSelectionCallback)(uint8_t hours, uint8_t minutes, uint8_t seconds);

// Values match TouchDialStyle in src/ts/config_clay.ts.
typedef enum { DIAL_TOUCH_RADIAL = 0, DIAL_TOUCH_COLUMNS = 1 } DialTouchStyle;

// Unknown values mean radial. If a dial exists, it is replaced once no touch
// is in progress.
void dial_touch_set_style(int style);
void dial_touch_create(Layer *parent, DialTouchSelectionCallback callback);
void dial_touch_destroy(void);
void dial_touch_enable(bool enable);
bool dial_touch_in_progress(void);
