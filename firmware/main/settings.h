// Persistent settings in NVS (namespace "vibe")
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool    valid;
    bool    swap;               // raw X drives screen Y
    int16_t x_min, x_max;       // raw value at screen x=0 / x=LCD_H_RES (min > max means inverted)
    int16_t y_min, y_max;
} touch_cal_t;

typedef struct {
    char        ssid[33];
    char        pass[65];
    char        eap_user[96];      // WPA2-Enterprise username; empty = WPA2-Personal
    char        eap_domain[64];    // optional RADIUS server domain for certificate validation
    uint8_t     token[32];
    bool        has_token;
    char        bridge_host[64];   // manual override; empty = mDNS
    uint16_t    bridge_port;
    bool        rot180;
    touch_cal_t cal;
    char        dev_id[16];        // "cyd-xxxx", derived from MAC
} settings_t;

extern settings_t g_settings;

void settings_load(void);
void settings_save_wifi(const char *ssid, const char *pass, const char *eap_user, const char *eap_domain);
void settings_save_token(const uint8_t token[32]);
void settings_clear_token(void);
void settings_save_bridge(const char *host, uint16_t port);
void settings_save_cal(const touch_cal_t *cal);
void settings_save_rot180(bool rot);
void settings_factory_reset(void);
