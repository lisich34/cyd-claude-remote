// Main UI. All ui_* functions take the LVGL lock themselves; call them from any task.
#pragma once
#include "cJSON.h"

typedef enum { CONN_NO_WIFI, CONN_SEARCHING, CONN_CONNECTING, CONN_ONLINE, CONN_ERROR } conn_state_t;

void ui_init(void);
void ui_show_main(void);
void ui_set_conn(conn_state_t st, const char *txt);
void ui_on_state(const char *st, const char *txt, const char *src, const char *proj);
void ui_on_log(const char *kind, const char *txt);
void ui_on_ask(const char *id, const char *tool, const char *sum, const char *det, const char *src, const char *proj);
void ui_on_ask_end(const char *id);
void ui_on_stats(int files, int add, int del, double cost, int secs);
void ui_on_conf(cJSON *conf);
void ui_on_sessions(cJSON *items);
void ui_clear_asks(void);

// Implemented in main.c: actions from the settings tab
void app_request_wifi_setup(void);
void app_request_calibration(void);
void app_toggle_rotation(void);
