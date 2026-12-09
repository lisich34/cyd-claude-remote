#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "settings";
static const char *NS = "vibe";

settings_t g_settings;

static void get_str(nvs_handle_t h, const char *key, char *out, size_t len)
{
    size_t n = len;
    if (nvs_get_str(h, key, out, &n) != ESP_OK) {
        out[0] = 0;
    }
}

void settings_load(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    memset(&g_settings, 0, sizeof(g_settings));
    g_settings.bridge_port = CONFIG_VIBE_BRIDGE_PORT;

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(g_settings.dev_id, sizeof(g_settings.dev_id), "cyd-%02x%02x", mac[4], mac[5]);

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        get_str(h, "ssid", g_settings.ssid, sizeof(g_settings.ssid));
        get_str(h, "pass", g_settings.pass, sizeof(g_settings.pass));
        get_str(h, "eapuser", g_settings.eap_user, sizeof(g_settings.eap_user));
        get_str(h, "eapdom", g_settings.eap_domain, sizeof(g_settings.eap_domain));
        get_str(h, "bhost", g_settings.bridge_host, sizeof(g_settings.bridge_host));
        uint16_t port;
        if (nvs_get_u16(h, "bport", &port) == ESP_OK && port) {
            g_settings.bridge_port = port;
        }
        size_t n = sizeof(g_settings.token);
        g_settings.has_token = nvs_get_blob(h, "token", g_settings.token, &n) == ESP_OK && n == 32;
        n = sizeof(g_settings.cal);
        if (nvs_get_blob(h, "cal", &g_settings.cal, &n) != ESP_OK || n != sizeof(g_settings.cal)) {
            g_settings.cal.valid = false;
        }
        uint8_t rot = 0;
        nvs_get_u8(h, "rot180", &rot);
        g_settings.rot180 = rot;
        nvs_close(h);
    }
    if (!g_settings.ssid[0] && CONFIG_VIBE_DEFAULT_SSID[0]) {
        strlcpy(g_settings.ssid, CONFIG_VIBE_DEFAULT_SSID, sizeof(g_settings.ssid));
        strlcpy(g_settings.pass, CONFIG_VIBE_DEFAULT_PASS, sizeof(g_settings.pass));
    }
    ESP_LOGI(TAG, "dev=%s ssid='%s' eap=%d token=%d host='%s' cal=%d",
             g_settings.dev_id, g_settings.ssid, g_settings.eap_user[0] != 0, g_settings.has_token, g_settings.bridge_host, g_settings.cal.valid);
}

static nvs_handle_t open_rw(void)
{
    nvs_handle_t h;
    ESP_ERROR_CHECK(nvs_open(NS, NVS_READWRITE, &h));
    return h;
}

void settings_save_wifi(const char *ssid, const char *pass, const char *eap_user, const char *eap_domain)
{
    strlcpy(g_settings.ssid, ssid, sizeof(g_settings.ssid));
    strlcpy(g_settings.pass, pass, sizeof(g_settings.pass));
    strlcpy(g_settings.eap_user, eap_user ? eap_user : "", sizeof(g_settings.eap_user));
    strlcpy(g_settings.eap_domain, eap_domain ? eap_domain : "", sizeof(g_settings.eap_domain));
    nvs_handle_t h = open_rw();
    nvs_set_str(h, "ssid", g_settings.ssid);
    nvs_set_str(h, "pass", g_settings.pass);
    nvs_set_str(h, "eapuser", g_settings.eap_user);
    nvs_set_str(h, "eapdom", g_settings.eap_domain);
    nvs_commit(h);
    nvs_close(h);
}

void settings_save_token(const uint8_t token[32])
{
    memcpy(g_settings.token, token, 32);
    g_settings.has_token = true;
    nvs_handle_t h = open_rw();
    nvs_set_blob(h, "token", token, 32);
    nvs_commit(h);
    nvs_close(h);
}

void settings_clear_token(void)
{
    memset(g_settings.token, 0, 32);
    g_settings.has_token = false;
    nvs_handle_t h = open_rw();
    nvs_erase_key(h, "token");
    nvs_commit(h);
    nvs_close(h);
}

void settings_save_bridge(const char *host, uint16_t port)
{
    strlcpy(g_settings.bridge_host, host ? host : "", sizeof(g_settings.bridge_host));
    g_settings.bridge_port = port ? port : CONFIG_VIBE_BRIDGE_PORT;
    nvs_handle_t h = open_rw();
    nvs_set_str(h, "bhost", g_settings.bridge_host);
    nvs_set_u16(h, "bport", g_settings.bridge_port);
    nvs_commit(h);
    nvs_close(h);
}

void settings_save_cal(const touch_cal_t *cal)
{
    g_settings.cal = *cal;
    nvs_handle_t h = open_rw();
    nvs_set_blob(h, "cal", cal, sizeof(*cal));
    nvs_commit(h);
    nvs_close(h);
}

void settings_save_rot180(bool rot)
{
    g_settings.rot180 = rot;
    nvs_handle_t h = open_rw();
    nvs_set_u8(h, "rot180", rot);
    nvs_commit(h);
    nvs_close(h);
}

void settings_factory_reset(void)
{
    nvs_handle_t h = open_rw();
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
}
