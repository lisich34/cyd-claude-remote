#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "settings.h"

void touch_init(void);
// Registers the LVGL pointer device. Call with the LVGL lock held.
lv_indev_t *touch_register_lvgl(void);
// Raw 12-bit reading, true while pressed (averaged, noise-filtered).
bool touch_read_raw(int16_t *x, int16_t *y);
void touch_set_cal(const touch_cal_t *cal);
// Compute calibration from raw readings at three screen targets: top-left, top-right, bottom-left.
touch_cal_t touch_compute_cal(const int16_t raw[3][2], const int16_t scr[3][2]);
