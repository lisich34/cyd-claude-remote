#pragma once
#include <stdbool.h>
#include "lvgl.h"

// Brings up the ILI9341 + LVGL (esp_lvgl_port). Returns the LVGL display.
lv_display_t *display_init(bool rot180);
void display_set_rot180(bool rot180);
void display_backlight(uint8_t percent);
