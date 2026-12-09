// Setup screens: touch calibration, WiFi, pairing, bridge address. Callbacks run in the LVGL task.
#pragma once
#include "lvgl.h"
#include "settings.h"

typedef void (*ui_cal_done_cb)(const touch_cal_t *cal);
typedef void (*ui_wifi_done_cb)(const char *ssid, const char *pass, const char *eap_user, const char *eap_domain);
typedef void (*ui_pair_done_cb)(const char *code);

void ui_setup_calibrate(ui_cal_done_cb done);
void ui_setup_wifi(const char *err, ui_wifi_done_cb done);
void ui_setup_pair(const char *err, ui_pair_done_cb done);
void ui_bridge_ip_dialog(void);
// Delete a setup screen after another screen was loaded (no-op for the main screen).
void ui_setup_discard(lv_obj_t *scr);
