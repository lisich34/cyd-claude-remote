#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char    ssid[33];
    int8_t  rssi;
    bool    secure;
    bool    enterprise;   // WPA2/WPA3-Enterprise: needs username + password
} wifi_ap_t;

void wifi_init(void);
// eap_user empty -> WPA2/WPA3-Personal. eap_domain non-empty -> verify the RADIUS server certificate
// against the built-in CA bundle and this domain name.
void wifi_connect(const char *ssid, const char *pass, const char *eap_user, const char *eap_domain);
bool wifi_wait_connected(int timeout_ms);
bool wifi_is_connected(void);
const char *wifi_ip_str(void);
// Blocking scan; returns number of unique APs written to out (strongest first).
int  wifi_scan(wifi_ap_t *out, int max);
