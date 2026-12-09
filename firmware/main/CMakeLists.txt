idf_component_register(
    SRCS "main.c" "display.c" "touch.c" "settings.c" "wifi.c" "proto.c" "net.c" "ui.c" "ui_setup.c" "led.c"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_driver_ledc esp_wifi esp_netif esp_event nvs_flash mbedtls esp_timer wpa_supplicant
)
