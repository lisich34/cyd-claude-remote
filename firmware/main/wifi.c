#include "wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_eap_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char *TAG = "wifi";
static EventGroupHandle_t s_ev;
#define BIT_GOT_IP BIT0
static char s_ip[16] = "-";
static bool s_want_connect;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_ev, BIT_GOT_IP);
        strcpy(s_ip, "-");
        if (s_want_connect) {
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "got ip %s", s_ip);
        xEventGroupSetBits(s_ev, BIT_GOT_IP);
    }
}

void wifi_init(void)
{
    s_ev = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, "vibe-remote");
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
}

void wifi_connect(const char *ssid, const char *pass, const char *eap_user, const char *eap_domain)
{
    bool eap = eap_user && eap_user[0];
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    if (!eap) {
        strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    }
    wc.sta.threshold.authmode = eap ? WIFI_AUTH_WPA2_ENTERPRISE : (pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN);
    wc.sta.pmf_cfg.capable = true;
    s_want_connect = false;
    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    if (eap) {
        // PEAP / TTLS with MSCHAPv2 inside, as used by eduroam and most company networks
        esp_eap_client_set_identity((const unsigned char *)eap_user, strlen(eap_user));
        esp_eap_client_set_username((const unsigned char *)eap_user, strlen(eap_user));
        esp_eap_client_set_password((const unsigned char *)pass, strlen(pass));
        esp_eap_client_set_ttls_phase2_method(ESP_EAP_TTLS_PHASE2_MSCHAPV2);
        if (eap_domain && eap_domain[0]) {
            esp_eap_client_use_default_cert_bundle(true);
            esp_err_t e = esp_eap_client_set_domain_name(eap_domain);
            ESP_LOGI(TAG, "EAP server cert check: domain '%s' (%s)", eap_domain, esp_err_to_name(e));
        } else {
            esp_eap_client_set_domain_name(NULL);
            ESP_LOGW(TAG, "EAP without server certificate check");
        }
        esp_wifi_sta_enterprise_enable();
    } else {
        esp_wifi_sta_enterprise_disable();
    }
    s_want_connect = true;
    esp_wifi_connect();
    ESP_LOGI(TAG, "connecting to '%s'%s", ssid, eap ? " (enterprise)" : "");
}

bool wifi_wait_connected(int timeout_ms)
{
    return xEventGroupWaitBits(s_ev, BIT_GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms)) & BIT_GOT_IP;
}

bool wifi_is_connected(void)
{
    return xEventGroupGetBits(s_ev) & BIT_GOT_IP;
}

const char *wifi_ip_str(void)
{
    return s_ip;
}

int wifi_scan(wifi_ap_t *out, int max)
{
    bool was = s_want_connect;
    if (!wifi_is_connected()) {
        s_want_connect = false;  // a pending connect attempt blocks scanning
        esp_wifi_disconnect();
    }
    wifi_scan_config_t sc = {.show_hidden = false};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) {
        s_want_connect = was;
        return 0;
    }
    uint16_t n = 24;
    wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
    esp_wifi_scan_get_ap_records(&n, recs);
    int count = 0;
    for (int i = 0; i < n && count < max; i++) {  // records come sorted by RSSI
        if (!recs[i].ssid[0]) {
            continue;
        }
        bool dup = false;
        for (int j = 0; j < count; j++) {
            dup |= strcmp(out[j].ssid, (char *)recs[i].ssid) == 0;
        }
        if (dup) {
            continue;
        }
        strlcpy(out[count].ssid, (char *)recs[i].ssid, sizeof(out[count].ssid));
        out[count].rssi = recs[i].rssi;
        wifi_auth_mode_t m = recs[i].authmode;
        out[count].secure = m != WIFI_AUTH_OPEN;
        out[count].enterprise = m == WIFI_AUTH_WPA2_ENTERPRISE || m == WIFI_AUTH_WPA3_ENTERPRISE ||
                                m == WIFI_AUTH_WPA2_WPA3_ENTERPRISE || m == WIFI_AUTH_WPA3_ENT_192;
        count++;
    }
    free(recs);
    s_want_connect = was;
    return count;
}
