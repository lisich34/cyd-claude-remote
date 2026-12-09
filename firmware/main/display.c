#include "display.h"

#include "board.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "sdkconfig.h"

static const char *TAG = "display";

#ifdef CONFIG_VIBE_LCD_SWAP_XY
#define LCD_SWAP_XY true
#else
#define LCD_SWAP_XY false
#endif
#ifdef CONFIG_VIBE_LCD_MIRROR_X
#define LCD_MIRROR_X true
#else
#define LCD_MIRROR_X false
#endif
#ifdef CONFIG_VIBE_LCD_MIRROR_Y
#define LCD_MIRROR_Y true
#else
#define LCD_MIRROR_Y false
#endif
#ifdef CONFIG_VIBE_LCD_BGR
#define LCD_BGR true
#else
#define LCD_BGR false
#endif
#ifdef CONFIG_VIBE_LCD_INVERT
#define LCD_INVERT true
#else
#define LCD_INVERT false
#endif
static esp_lcd_panel_handle_t s_panel;
static lv_display_t *s_disp;

#define DRAW_BUF_LINES 30

static void backlight_init(void)
{
    ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_1, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&t));
    ledc_channel_config_t c = {
        .gpio_num = LCD_PIN_BL, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_1,
        .timer_sel = LEDC_TIMER_1, .duty = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&c));
}

void display_backlight(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, percent * 255 / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

static void apply_orientation(bool rot180)
{
    bool mx = LCD_MIRROR_X;
    bool my = LCD_MIRROR_Y;
    if (rot180) {
        mx = !mx;
        my = !my;
    }
    esp_lcd_panel_swap_xy(s_panel, LCD_SWAP_XY);
    esp_lcd_panel_mirror(s_panel, mx, my);
}

void display_set_rot180(bool rot180)
{
    if (lvgl_port_lock(0)) {
        apply_orientation(rot180);
        lv_obj_invalidate(lv_screen_active());
        lvgl_port_unlock();
    }
}

lv_display_t *display_init(bool rot180)
{
    backlight_init();

    spi_bus_config_t bus = {
        .sclk_io_num = LCD_PIN_SCLK, .mosi_io_num = LCD_PIN_MOSI, .miso_io_num = LCD_PIN_MISO,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * DRAW_BUF_LINES * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = ILI9341_PANEL_IO_SPI_CONFIG(LCD_PIN_CS, LCD_PIN_DC, NULL, NULL);
    io_cfg.pclk_hz = CONFIG_VIBE_LCD_PCLK_MHZ * 1000 * 1000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_cfg, &io));

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_PIN_RST,
        .rgb_ele_order = LCD_BGR ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
#ifdef CONFIG_VIBE_LCD_ST7789
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &panel_cfg, &s_panel));
#else
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io, &panel_cfg, &s_panel));
#endif
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    esp_lcd_panel_invert_color(s_panel, LCD_INVERT);
    apply_orientation(rot180);
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

    lvgl_port_cfg_t lp = ESP_LVGL_PORT_INIT_CONFIG();
    lp.task_stack = 8192;
    lp.task_priority = 4;
    ESP_ERROR_CHECK(lvgl_port_init(&lp));

    lvgl_port_display_cfg_t dc = {
        .io_handle = io,
        .panel_handle = s_panel,
        .buffer_size = LCD_H_RES * DRAW_BUF_LINES,
        .double_buffer = true,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = LCD_SWAP_XY,
            .mirror_x = LCD_MIRROR_X,
            .mirror_y = LCD_MIRROR_Y,
        },
        .flags = {.buff_dma = true, .swap_bytes = true},
    };
    s_disp = lvgl_port_add_disp(&dc);
    // lvgl_port_add_disp re-applies .rotation; apply the user's 180-degree preference on top
    apply_orientation(rot180);
    display_backlight(90);
    ESP_LOGI(TAG, "%s %dx%d ready (invert=%d bgr=%d)",
#ifdef CONFIG_VIBE_LCD_ST7789
             "ST7789",
#else
             "ILI9341",
#endif
             LCD_H_RES, LCD_V_RES, LCD_INVERT, LCD_BGR);
    return s_disp;
}
