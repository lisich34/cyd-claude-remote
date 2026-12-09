// Vibe Remote: a CYD (ESP32-2432S028) remote for Claude Code. See README.md / PROTOCOL.md.
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "display.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "led.h"
#include "net.h"
#include "proto.h"
#include "settings.h"
#include "touch.h"
#include "ui.h"
#include "ui_setup.h"
#include "wifi.h"

static const char *TAG = "main";

#define EV_CAL   BIT0
#define EV_CREDS BIT1
static EventGroupHandle_t s_ev;
static bool s_net_started;

static void on_cal(const touch_cal_t *cal)
{
    bool first = !g_settings.cal.valid;
    settings_save_cal(cal);
    touch_set_cal(cal);
    xEventGroupSetBits(s_ev, EV_CAL);
    if (!first || s_net_started) {
        ui_show_main();
    }
}

static void on_wifi(const char *ssid, const char *pass, const char *eap_user, const char *eap_domain)
{
    settings_save_wifi(ssid, pass, eap_user, eap_domain);
    wifi_connect(ssid, pass, eap_user, eap_domain);
    ui_show_main();
    ui_set_conn(CONN_NO_WIFI, "Connecting to WiFi...");
    xEventGroupSetBits(s_ev, EV_CREDS);
}

void app_request_wifi_setup(void)
{
    ui_setup_wifi(NULL, on_wifi);
}

void app_request_calibration(void)
{
    ui_setup_calibrate(on_cal);
}

void app_toggle_rotation(void)
{
    settings_save_rot180(!g_settings.rot180);
    display_set_rot180(g_settings.rot180);
    ui_setup_calibrate(on_cal);  // touch axes flip too
}

// Escape hatch for a bad calibration: hold the BOOT button for 2 s while the app runs.
// (Holding BOOT *during* reset would start the ROM download mode instead of the app.)
static void boot_watch_task(void *arg)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << BOOT_BTN_PIN, .mode = GPIO_MODE_INPUT, .pull_up_en = 1};
    gpio_config(&io);
    int held = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        held = gpio_get_level(BOOT_BTN_PIN) == 0 ? held + 1 : 0;
        if (held == 20) {
            ESP_LOGI(TAG, "BOOT held: recalibrating touch");
            beep(1800, 80);
            ui_setup_calibrate(on_cal);
        }
    }
}

void app_main(void)
{
    s_ev = xEventGroupCreate();
    settings_load();
    led_init();
    proto_init();
    display_init(g_settings.rot180);
    touch_init();
    if (g_settings.cal.valid) {
        touch_set_cal(&g_settings.cal);
    }
    if (lvgl_port_lock(0)) {
        touch_register_lvgl();
        ui_init();
        lvgl_port_unlock();
    }
    wifi_init();

    xTaskCreate(boot_watch_task, "bootbtn", 3072, NULL, 2, NULL);
    if (!g_settings.cal.valid) {
        ui_setup_calibrate(on_cal);
        xEventGroupWaitBits(s_ev, EV_CAL, pdTRUE, pdTRUE, portMAX_DELAY);
    }

    if (!g_settings.ssid[0]) {
        ui_setup_wifi(NULL, on_wifi);
        xEventGroupWaitBits(s_ev, EV_CREDS, pdTRUE, pdTRUE, portMAX_DELAY);
    } else {
        wifi_connect(g_settings.ssid, g_settings.pass, g_settings.eap_user, g_settings.eap_domain);
        ui_show_main();
        ui_set_conn(CONN_NO_WIFI, "Connecting to WiFi...");
    }
    while (!wifi_wait_connected(g_settings.eap_user[0] ? 30000 : 20000)) {
        char err[128];
        snprintf(err, sizeof(err), "Could not connect to \"%s\".%s", g_settings.ssid,
                 g_settings.eap_user[0] ? " Check username/password/domain." : "");
        ui_setup_wifi(err, on_wifi);
        xEventGroupWaitBits(s_ev, EV_CREDS, pdTRUE, pdTRUE, portMAX_DELAY);
    }
    ui_on_log("info", "WiFi connected");
    s_net_started = true;
    net_start();
    ESP_LOGI(TAG, "running; free heap %u", (unsigned)esp_get_free_heap_size());
}
